#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::platform {

/// Absolute UTF-8 executable path; available before platform initialization. Empty on OS failure.
[[nodiscard]] MOSAIC_PLATFORM_API std::string GetExecutablePath();

struct ProcessDesc {
  /// UTF-8 path, or a name looked up in PATH. A relative path is relative to the caller's working
  /// directory. No shell is involved, and Windows batch files (.bat, .cmd) are refused because
  /// their argument quoting is unsafe.
  std::string program{};
  std::vector<std::string> args{}; ///< UTF-8, without the program.
  std::string working_directory{}; ///< UTF-8; empty: the caller's.
  /// Collect stdout and stderr together for ReadOutput; otherwise they are inherited. stdin is
  /// always empty.
  bool capture_output = false;
};

/// A started program. A moved-from Process may only be destroyed or assigned to. Not thread-safe.
class MOSAIC_PLATFORM_API Process {
public:
  /// Fails with FileNotFound if the program does not exist, InvalidArgument for a batch file or
  /// text that cannot be passed on, and IoFailure otherwise.
  [[nodiscard]] static Result<Process> Start(const ProcessDesc &desc);

  Process(Process &&) noexcept;
  Process &operator=(Process &&) noexcept;
  /// Terminates the program and what it started, if still running. On Windows this also ends
  /// descendants that outlived the program.
  ~Process();

  /// Captured output since the last call. Never blocks. Output that is still buffered when the
  /// program has ended can be read afterwards.
  [[nodiscard]] std::string ReadOutput();
  /// Exit code once the program has ended (POSIX: 128 + signal number if killed). Never blocks.
  [[nodiscard]] std::optional<i32> TryWait();
  /// Blocks until the program ends; -1 if the OS cannot report it. Keeps draining captured output
  /// into the buffer ReadOutput returns, so a program that writes much cannot stall.
  i32 Wait();
  /// Ends the program and everything it started.
  void Terminate();

private:
  struct Impl;
  explicit Process(std::unique_ptr<Impl> impl) noexcept;
  std::unique_ptr<Impl> impl_;
};

/// Starts a program without waiting for it and without tying its lifetime to the caller
/// (for example, opening a file in an external code editor). `capture_output` is ignored.
/// Fails with FileNotFound if the program does not exist, InvalidArgument for a batch file or
/// text that cannot be passed on, and IoFailure otherwise.
[[nodiscard]] MOSAIC_PLATFORM_API VoidResult LaunchDetached(const ProcessDesc &desc);

/// Shows the UTF-8 path in the system's file manager without waiting for it: a directory is
/// opened, a file is selected (Linux opens the directory that holds it).
[[nodiscard]] MOSAIC_PLATFORM_API VoidResult ShowInFileManager(std::string_view path);

} // namespace mosaic::platform
