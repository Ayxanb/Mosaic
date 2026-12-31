#include <doctest.h>

#include <mosaic/platform/process.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;
using mosaic::ErrorCategory;
using mosaic::platform::Process;
using mosaic::platform::ProcessDesc;

/* A new folder each time: a program that an earlier case started may still run in its folder, and
   Windows then refuses to delete it. */
struct TempDir {
  fs::path path = fs::temp_directory_path() / fs::path(u8"mosaic process \u00e9\u65e5");
  TempDir() {
    static int count = 0;
    path += std::to_string(count++);
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code error;
    fs::remove_all(path, error);
  }
  [[nodiscard]] std::string Utf8() const {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
  }
  void Write(const char *name, const std::string &text) const {
    std::ofstream(path / name, std::ios::binary) << text;
  }
};

ProcessDesc CMake(const TempDir &dir, std::vector<std::string> args) {
  return {.program = MOSAIC_TEST_CMAKE,
          .args = std::move(args),
          .working_directory = dir.Utf8(),
          .capture_output = true};
}

std::string WithoutCr(std::string text) {
  std::erase(text, '\r');
  return text;
}

bool WaitForFile(const fs::path &path) {
  for (int i = 0; i < 1000 && !fs::exists(path); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return fs::exists(path);
}

} // namespace

TEST_CASE("Process passes arguments unchanged and reports output and exit code") {
  const TempDir dir;
  dir.Write("dump.cmake",
            "foreach(i RANGE 4 8)\n  message(\"[${CMAKE_ARGV${i}}]\")\nendforeach()\n");
  auto process = Process::Start(CMake(
      dir, {"-P", "dump.cmake", "--", "a b", "say \"hi\"", "tail\\", "sp ace\\\\", "x\\\"y"}));
  REQUIRE(process.has_value());
  CHECK(process->Wait() == 0);
  CHECK(process->TryWait() == 0);
  CHECK(WithoutCr(process->ReadOutput()) ==
        "[a b]\n[say \"hi\"]\n[tail\\]\n[sp ace\\\\]\n[x\\\"y]\n");
  CHECK(process->ReadOutput().empty());

  auto failing = Process::Start(CMake(dir, {"-E", "false"}));
  REQUIRE(failing.has_value());
  CHECK(failing->Wait() == 1);
}

TEST_CASE("Process passes non-ASCII text and runs in the working directory") {
  const TempDir dir;
  auto process = Process::Start(CMake(dir, {"-E", "touch", "\xc3\xa9 \xe6\x97\xa5.txt"}));
  REQUIRE(process.has_value());
  CHECK(process->Wait() == 0);
  CHECK(fs::exists(dir.path / fs::path(u8"\u00e9 \u65e5.txt")));
}

TEST_CASE("Process tells a missing program from a refused one") {
  const TempDir dir;
  for (const char *name : {"mosaic-no-such-program", "./mosaic-no-such-program"}) {
    const auto missing = Process::Start({.program = name});
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().category == ErrorCategory::FileNotFound);
  }
  dir.Write("run.BAT", "exit 0\r\n");
  const auto batch = Process::Start({.program = dir.Utf8() + "/run.BAT"});
  REQUIRE_FALSE(batch.has_value());
  CHECK(batch.error().category == ErrorCategory::InvalidArgument);

  ProcessDesc desc = CMake(dir, {"-E", "true"});
  desc.working_directory += "/absent";
  const auto nowhere = Process::Start(desc);
  REQUIRE_FALSE(nowhere.has_value());
  CHECK(nowhere.error().category == ErrorCategory::IoFailure);
}

TEST_CASE("Process::Wait drains more output than a pipe holds") {
  const TempDir dir;
  const std::string text(1u << 21, 'x');
  dir.Write("big.txt", text);
  auto process = Process::Start(CMake(dir, {"-E", "cat", "big.txt"}));
  REQUIRE(process.has_value());
  CHECK(process->Wait() == 0);
  std::string output = process->ReadOutput();
  for (std::string more = process->ReadOutput(); !more.empty(); more = process->ReadOutput())
    output += more;
  CHECK(output.size() == text.size());
}

TEST_CASE("Process::Terminate and the destructor end the whole tree") {
  const TempDir dir;
  dir.Write("slow.cmake", "file(TOUCH started)\nexecute_process(COMMAND \"${CMAKE_COMMAND}\" -E "
                          "sleep 2)\nfile(TOUCH finished)\n");
  /* "-E env" runs the script in a grandchild. */
  const ProcessDesc desc = CMake(dir, {"-E", "env", MOSAIC_TEST_CMAKE, "-P", "slow.cmake"});
  for (const bool destroy : {false, true}) {
    fs::remove(dir.path / "started");
    {
      auto process = Process::Start(desc);
      REQUIRE(process.has_value());
      REQUIRE(WaitForFile(dir.path / "started"));
      CHECK_FALSE(process->TryWait().has_value());
      if (!destroy) {
        process->Terminate();
        CHECK(process->TryWait().has_value());
      }
    }
    std::this_thread::sleep_for(std::chrono::seconds(3));
    CHECK_FALSE(fs::exists(dir.path / "finished"));
  }
}

TEST_CASE("LaunchDetached starts a program that outlives the call") {
  const TempDir dir;
  dir.Write("detached.cmake",
            "file(WRITE \"${CMAKE_CURRENT_SOURCE_DIR}/out.txt\" \"${CMAKE_ARGV4}\")\n");
  const mosaic::VoidResult started = mosaic::platform::LaunchDetached(
      CMake(dir, {"-P", "detached.cmake", "--", "hello detached"}));
  REQUIRE_MESSAGE(started.has_value(), started.error().message);
  REQUIRE(WaitForFile(dir.path / "out.txt"));
  std::ifstream in(dir.path / "out.txt", std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), {});
  CHECK(text == "hello detached");

  const auto missing =
      mosaic::platform::LaunchDetached({.program = "mosaic-no-such-detached-program"});
  REQUIRE_FALSE(missing.has_value());
  CHECK(missing.error().category == ErrorCategory::FileNotFound);

  dir.Write("run.bat", "exit 0\r\n");
  const auto batch = mosaic::platform::LaunchDetached({.program = dir.Utf8() + "/run.bat"});
  REQUIRE_FALSE(batch.has_value());
  CHECK(batch.error().category == ErrorCategory::InvalidArgument);

  ProcessDesc bad_dir = CMake(dir, {"-E", "true"});
  bad_dir.working_directory += "/absent";
  const auto nowhere = mosaic::platform::LaunchDetached(bad_dir);
  REQUIRE_FALSE(nowhere.has_value());
  CHECK(nowhere.error().category == ErrorCategory::IoFailure);
}

TEST_CASE("Moved-from Process methods are safe no-ops without null dereference") {
  const TempDir dir;
  auto started = Process::Start(CMake(dir, {"-E", "true"}));
  REQUIRE(started.has_value());

  Process moved_to = std::move(*started);
  Process &moved_from = *started;

  CHECK(moved_from.ReadOutput().empty());
  CHECK_FALSE(moved_from.TryWait().has_value());
  CHECK(moved_from.Wait() == -1);
  moved_from.Terminate();

  CHECK(moved_to.Wait() == 0);
}
