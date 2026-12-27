/* Test runner. GPU-free: no device, no swapchain, no shader compilation. The
 * job system is initialised because Scene loading and several engine paths
 * dispatch parallel jobs internally. */

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest.h>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/core/logging.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <mosaic/base/path_arg.hpp>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

long GetPid() noexcept {
#ifdef _WIN32
  return static_cast<long>(_getpid());
#else
  return static_cast<long>(getpid());
#endif
}

class ScopedEnvVar {
public:
  ScopedEnvVar(std::string name, const std::string &value) : name_(std::move(name)) {
    if (const char *existing = std::getenv(name_.c_str()))
      previous_ = existing;
    Set(value.c_str());
  }
  ~ScopedEnvVar() {
    if (previous_.has_value())
      Set(previous_->c_str());
    else
      Unset();
  }
  ScopedEnvVar(const ScopedEnvVar &) = delete;
  ScopedEnvVar &operator=(const ScopedEnvVar &) = delete;

private:
  void Set(const char *value) const noexcept {
#ifdef _WIN32
    _putenv_s(name_.c_str(), value);
#else
    ::setenv(name_.c_str(), value, 1);
#endif
  }
  void Unset() const noexcept {
#ifdef _WIN32
    _putenv_s(name_.c_str(), "");
#else
    ::unsetenv(name_.c_str());
#endif
  }

  std::string name_;
  std::optional<std::string> previous_;
};

class TestTemporaryDirectory {
public:
  explicit TestTemporaryDirectory(const char *executable) {
    const auto root = std::filesystem::weakly_canonical(
        std::filesystem::absolute(executable).parent_path() / "test-tmp");
    directory_ = root / std::to_string(GetPid());
    if (std::filesystem::weakly_canonical(directory_).parent_path() != root) {
      std::fprintf(stderr, "Test temporary directory escapes its output root\n");
      std::abort();
    }
    std::filesystem::create_directories(directory_);
    const std::string dir = directory_.string();
    tmp_.emplace("TMP", dir);
    temp_.emplace("TEMP", dir);
#ifndef _WIN32
    tmpdir_.emplace("TMPDIR", dir);
#endif
  }
  ~TestTemporaryDirectory() {
#ifndef _WIN32
    tmpdir_.reset();
#endif
    temp_.reset();
    tmp_.reset();
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

private:
  std::filesystem::path directory_;
  std::optional<ScopedEnvVar> tmp_;
  std::optional<ScopedEnvVar> temp_;
#ifndef _WIN32
  std::optional<ScopedEnvVar> tmpdir_;
#endif
};

} /* namespace */

int main(int argc, char **argv) {
  if (argc >= 4 && std::string_view(argv[1]) == "cook-shader") {
    std::error_code ec;
    const auto src = mosaic::PathFromUtf8<std::filesystem::path>(argv[2]);
    const auto dst = mosaic::PathFromUtf8<std::filesystem::path>(argv[3]);
    if (!std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing,
                                    ec)) {
      std::fprintf(stderr, "missing source: %s\n", argv[2]);
      return 1;
    }
    return 0;
  }
  const TestTemporaryDirectory temporary(argv[0]);
  /* The runner owns logging, so App instances under test never open session
   * log files in the user data directory. */
  mosaic::logging::Initialize();
  /* Modules register explicitly via mosaic::modules. */
  mosaic::jobsystem::Initialize();

  doctest::Context context(argc, argv);
  const int rc = context.run();

  mosaic::jobsystem::Shutdown();
  mosaic::logging::Shutdown();
  return rc;
}
