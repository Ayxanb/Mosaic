#include <doctest.h>

#include <mosaic/platform/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

using namespace mosaic;
namespace fs = std::filesystem;

/* GPU-free coverage for mosaic::platform::fs - the single seam the rest of the
   engine reads and writes files through (including the ReadOverlay hook the
   assets/archive layer installs for .gpak-mounted reads, see
   asset_archive.hpp). */

namespace {
fs::path TempDir() {
  static std::atomic<int> counter{0};
  fs::path dir =
      fs::temp_directory_path() / "gengine_platform_fs_test" / std::to_string(counter.fetch_add(1));
  fs::create_directories(dir);
  return dir;
}
} /* namespace */

TEST_CASE("platform::fs WriteFile + ReadFile round-trip raw bytes and create "
          "parent dirs") {
  const fs::path dir = TempDir();
  const fs::path path = dir / "nested" / "blob.bin";

  const std::vector<std::byte> data = {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{0xff}};
  REQUIRE(platform::fs::WriteFile(path, data));
  CHECK(platform::fs::Exists(path));

  std::vector<std::byte> readback;
  REQUIRE(platform::fs::ReadFile(path, &readback));
  CHECK(readback == data);

  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("platform::fs WriteTextFile + ReadTextFile round-trip UTF-8 text") {
  const fs::path dir = TempDir();
  const fs::path path = dir / "notes.txt";

  REQUIRE(platform::fs::WriteTextFile(path, "hello engine\nsecond line"));

  std::string text;
  REQUIRE(platform::fs::ReadTextFile(path, &text));
  CHECK(text == "hello engine\nsecond line");

  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("platform::fs ReadFile/ReadTextFile on a missing path fail without "
          "throwing") {
  const fs::path missing = TempDir() / "does_not_exist.bin";

  std::vector<std::byte> bytes;
  CHECK_FALSE(platform::fs::ReadFile(missing, &bytes));

  std::string text;
  CHECK_FALSE(platform::fs::ReadTextFile(missing, &text));
}

TEST_CASE("platform::fs ReadFile/ReadTextFile on a directory return an error") {
  const fs::path dir = TempDir();

  std::vector<std::byte> bytes;
  const VoidResult raw = platform::fs::ReadFile(dir, &bytes);
  REQUIRE_FALSE(raw.has_value());
  CHECK(raw.error().category == ErrorCategory::FileNotFound);

  std::string text;
  const VoidResult read = platform::fs::ReadTextFile(dir, &text);
  REQUIRE_FALSE(read.has_value());
  CHECK(read.error().category == ErrorCategory::FileNotFound);

  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("platform::fs Exists/IsDirectory/CreateDirectories/LastWriteTime") {
  const fs::path dir = TempDir();
  CHECK(platform::fs::IsDirectory(dir));
  CHECK_FALSE(platform::fs::IsDirectory(dir / "nope"));

  const fs::path deeper = dir / "a" / "b" / "c";
  CHECK(platform::fs::CreateDirectories(deeper));
  CHECK(platform::fs::IsDirectory(deeper));

  const fs::path file = dir / "stamped.txt";
  REQUIRE(platform::fs::WriteTextFile(file, "x"));
  const i64 stamp = platform::fs::LastWriteTime(file);
  CHECK(stamp != 0);

  /* A missing file doesn't throw and reports the 0 sentinel. */
  CHECK(platform::fs::LastWriteTime(dir / "missing.txt") == 0);

  /* A regular file cannot be turned into a directory. */
  const VoidResult blocked = platform::fs::CreateDirectories(file / "child");
  REQUIRE_FALSE(blocked.has_value());
  CHECK(blocked.error().category == ErrorCategory::IoFailure);
  CHECK(blocked.error().message.find("stamped.txt") != std::string::npos);

  std::vector<u32> words;
  const VoidResult ragged = platform::ReadFileAs<u32>(&words, file);
  REQUIRE_FALSE(ragged.has_value());
  CHECK(ragged.error().category == ErrorCategory::ParseFailure);
  const VoidResult absent = platform::ReadFileAs<u32>(&words, dir / "missing.bin");
  REQUIRE_FALSE(absent.has_value());
  CHECK(absent.error().category == ErrorCategory::FileNotFound);

  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("platform::fs::SetReadOverlay intercepts reads before disk, nullptr "
          "restores disk") {
  const fs::path dir = TempDir();
  const fs::path path = dir / "on_disk.txt";
  REQUIRE(platform::fs::WriteTextFile(path, "from-disk"));

  /* SetReadOverlay takes a plain function pointer (no captures) - every path is
     a hit here, which is enough to prove the overlay short-circuits disk reads.
   */
  platform::fs::SetReadOverlay([](std::string_view, std::vector<std::byte> *out) -> bool {
    if (out) {
      const std::string_view overlay = "from-overlay";
      out->assign(reinterpret_cast<const std::byte *>(overlay.data()),
                  reinterpret_cast<const std::byte *>(overlay.data()) + overlay.size());
    }
    return true;
  });

  std::vector<std::byte> bytes;
  REQUIRE(platform::fs::ReadFile(path, &bytes));
  std::string as_text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  CHECK(as_text == "from-overlay");

  platform::fs::SetReadOverlay(nullptr);

  bytes.clear();
  REQUIRE(platform::fs::ReadFile(path, &bytes));
  std::string after(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  CHECK(after == "from-disk");

  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("platform::fs ReadFile survives a control-character path and fails "
          "cleanly") {
  /* tripwire coverage: a corrupt (dangling-source) path must produce a clean
     false + forensics log, never a crash inside the forensics helper itself. */
  std::vector<std::byte> out;
  const fs::path corrupt{std::wstring{L"zz\x01\x02\x03.bin"}};
  CHECK_FALSE(platform::fs::ReadFile(corrupt, &out));

  std::string text;
  CHECK_FALSE(platform::fs::ReadTextFile(corrupt, &text));
}

TEST_CASE("platform::fs WriteFileAtomic takes relative paths and replaces the older file") {
  const fs::path root = TempDir();
  const fs::path dir = fs::relative(root) / "nested";
  REQUIRE(dir.is_relative());
  const std::string path = dir.generic_string() + "/state.bin";
  const std::string older = "older content";
  const std::string newer = "newer";
  REQUIRE(platform::fs::WriteFileAtomic(path, std::as_bytes(std::span{older})));
  REQUIRE(platform::fs::WriteFileAtomic(path, std::as_bytes(std::span{newer})));

  std::string text;
  REQUIRE(platform::fs::ReadTextFile(path, &text));
  CHECK(text == newer);
  CHECK(std::distance(fs::directory_iterator(dir), fs::directory_iterator()) == 1);

  std::error_code ec;
  fs::remove_all(root, ec);
}

TEST_CASE("platform::fs WriteFileAtomic outlasts a program that has the older file open briefly") {
  const fs::path dir = TempDir();
  const fs::path target = dir / "state.bin";
  const std::string older = "older";
  const std::string newer = "newer content";
  REQUIRE(platform::fs::WriteFileAtomic(target, std::as_bytes(std::span{older})));

  /* On Windows a stream does not share deletion, so that nothing can replace the file. */
  std::ifstream held(target, std::ios::binary);
  REQUIRE(held.is_open());
  std::thread release([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    held.close();
  });
  const VoidResult written = platform::fs::WriteFileAtomic(target, std::as_bytes(std::span{newer}));
  release.join();
  INFO((written ? std::string() : written.error().message));
  CHECK(written.has_value());
  std::string text;
  REQUIRE(platform::fs::ReadTextFile(target, &text));
  CHECK(text == newer);
  CHECK(std::distance(fs::directory_iterator(dir), fs::directory_iterator()) == 1);

  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("platform::fs WriteFileAtomic handles concurrent writers to the same path cleanly") {
  const fs::path dir = TempDir();
  const fs::path target = dir / "shared_state.bin";

  constexpr int kThreads = 8;
  constexpr int kIters = 20;
  std::mutex errors_mutex;
  std::string errors;
  std::vector<std::thread> writers;
  writers.reserve(kThreads);

  for (int t = 0; t < kThreads; ++t) {
    writers.emplace_back([&, t]() {
      const char fill = static_cast<char>('A' + t);
      const std::string payload(512u, fill);
      const auto bytes = std::as_bytes(std::span{payload.data(), payload.size()});
      for (int i = 0; i < kIters; ++i) {
        if (const VoidResult written = platform::fs::WriteFileAtomic(target, bytes); !written) {
          const std::lock_guard lock(errors_mutex);
          errors += written.error().message + "\n";
        }
      }
    });
  }
  for (auto &th : writers)
    th.join();

  CHECK(errors == "");

  std::string final_text;
  REQUIRE(platform::fs::ReadTextFile(target, &final_text));
  REQUIRE(final_text.size() == 512u);
  CHECK(final_text == std::string(512u, final_text[0]));

  u32 leftover_tmp = 0u;
  for (const auto &entry : fs::directory_iterator(dir)) {
    if (entry.path().extension() == ".tmp")
      ++leftover_tmp;
  }
  CHECK(leftover_tmp == 0u);

  std::error_code ec;
  fs::remove_all(dir, ec);
}
