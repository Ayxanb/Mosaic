#include <mosaic/base/defines.hpp>
#if !defined(MOSAIC_PLATFORM_WINDOWS)

#include <mosaic/platform/process.hpp>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

#if defined(MOSAIC_PLATFORM_MACOS)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#endif

#if !defined(MOSAIC_PLATFORM_MACOS)
extern char **environ;
#endif

namespace mosaic::platform {

std::string GetExecutablePath() {
#if defined(MOSAIC_PLATFORM_MACOS)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  if (size == 0)
    return {};
  std::string buf(size, '\0');
  if (_NSGetExecutablePath(buf.data(), &size) != 0)
    return {};
  std::error_code error;
  const std::filesystem::path path(buf.c_str());
  const auto resolved = std::filesystem::weakly_canonical(path, error);
  return error ? path.string() : resolved.string();
#else
  for (size_t size = 256; size <= (1u << 20); size *= 2) {
    std::string buffer(size, '\0');
    const ssize_t length = readlink("/proc/self/exe", buffer.data(), buffer.size());
    if (length <= 0)
      return {};
    if (static_cast<size_t>(length) < size) {
      buffer.resize(static_cast<size_t>(length));
      return buffer;
    }
  }
  return {};
#endif
}

namespace {

[[nodiscard]] std::unexpected<Error> Fail(ErrorCategory category, const std::string &what) {
  return std::unexpected(Error{category, what});
}

[[nodiscard]] std::unexpected<Error> OsFail(const std::string &what, int code) {
  return Fail(code == ENOENT ? ErrorCategory::FileNotFound : ErrorCategory::IoFailure,
              what + ": " + std::strerror(code));
}

struct Fd {
  int value = -1;
  Fd() = default;
  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;
  ~Fd() { Reset(); }
  void Reset() {
    if (value >= 0)
      close(value);
    value = -1;
  }
};

/* posix_spawnp with stdin from /dev/null; returns 0 or an errno value. A group of its own lets
   the whole tree be signalled. output < 0 inherits stdout and stderr. */
[[nodiscard]] int Spawn(pid_t &pid, const std::string &program,
                        const std::vector<std::string> &args, const std::string &directory,
                        int output) {
  /* posix_spawnp takes mutable strings. */
  std::vector<std::string> text{program};
  text.insert(text.end(), args.begin(), args.end());
  std::vector<char *> argv;
  for (std::string &item : text)
    argv.push_back(item.data());
  argv.push_back(nullptr);
#if defined(MOSAIC_PLATFORM_MACOS)
  char **const envp = *_NSGetEnviron();
#else
  char **const envp = environ;
#endif
  posix_spawn_file_actions_t actions;
  int code = posix_spawn_file_actions_init(&actions);
  if (code != 0)
    return code;
  posix_spawnattr_t attributes;
  code = posix_spawnattr_init(&attributes);
  if (code != 0) {
    posix_spawn_file_actions_destroy(&actions);
    return code;
  }
  code = posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  if (code == 0 && output >= 0)
    code = posix_spawn_file_actions_adddup2(&actions, output, 1);
  if (code == 0 && output >= 0)
    code = posix_spawn_file_actions_adddup2(&actions, output, 2);
  if (code == 0 && !directory.empty())
    code = posix_spawn_file_actions_addchdir_np(&actions, directory.c_str());
  if (code == 0)
    code = posix_spawnattr_setpgroup(&attributes, 0);
  if (code == 0)
    code = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
  if (code == 0)
    code = posix_spawnp(&pid, program.c_str(), &actions, &attributes, argv.data(), envp);
  posix_spawnattr_destroy(&attributes);
  posix_spawn_file_actions_destroy(&actions);
  return code;
}

/* Double-fork detached launch with an O_CLOEXEC error pipe: the intermediate
   child exits immediately and is reaped synchronously so no zombie and no
   detached reaper thread remain, while exec/chdir errors still return exact errno. */
[[nodiscard]] int SpawnDetached(const std::string &program, const std::vector<std::string> &args,
                                const std::string &directory) {
  std::vector<std::string> text{program};
  text.insert(text.end(), args.begin(), args.end());
  std::vector<char *> argv;
  argv.reserve(text.size() + 1u);
  for (std::string &item : text)
    argv.push_back(item.data());
  argv.push_back(nullptr);
  const char *const prog_cstr = program.c_str();
  const char *const dir_cstr = directory.empty() ? nullptr : directory.c_str();

  int err_pipe[2] = {-1, -1};
#if defined(MOSAIC_PLATFORM_MACOS)
  if (pipe(err_pipe) != 0)
    return errno;
  fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);
  fcntl(err_pipe[1], F_SETFD, FD_CLOEXEC);
#else
  if (pipe2(err_pipe, O_CLOEXEC) != 0)
    return errno;
#endif
  Fd read_end;
  Fd write_end;
  read_end.value = err_pipe[0];
  write_end.value = err_pipe[1];
  if (write_end.value <= 2) {
    const int moved = fcntl(write_end.value, F_DUPFD_CLOEXEC, 3);
    if (moved < 0)
      return errno;
    write_end.Reset();
    write_end.value = moved;
  }

  const auto write_errno_and_exit = [](int fd, int err) noexcept {
    const char *p = reinterpret_cast<const char *>(&err);
    size_t rem = sizeof(err);
    while (rem > 0u) {
      const ssize_t n = ::write(fd, p, rem);
      if (n < 0) {
        if (errno == EINTR)
          continue;
        break;
      }
      if (n == 0)
        break;
      p += n;
      rem -= static_cast<size_t>(n);
    }
    ::close(fd);
    ::_exit(127);
  };

  const pid_t mid = ::fork();
  if (mid < 0)
    return errno;
  if (mid == 0) {
    ::close(read_end.value);
    (void)::setsid();
    const pid_t grand = ::fork();
    if (grand < 0)
      write_errno_and_exit(write_end.value, errno);
    if (grand > 0)
      ::_exit(0);

    const int devnull = ::open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
      (void)::dup2(devnull, 0);
      if (devnull > 2)
        ::close(devnull);
    }
    if (dir_cstr != nullptr && ::chdir(dir_cstr) != 0)
      write_errno_and_exit(write_end.value, errno);
    ::execvp(prog_cstr, argv.data());
    write_errno_and_exit(write_end.value, errno);
  }

  write_end.Reset();
  while (::waitpid(mid, nullptr, 0) < 0 && errno == EINTR) {
  }

  int child_errno = 0;
  char *dst = reinterpret_cast<char *>(&child_errno);
  size_t total = 0u;
  while (total < sizeof(child_errno)) {
    const ssize_t n = ::read(read_end.value, dst + total, sizeof(child_errno) - total);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (n == 0)
      break;
    total += static_cast<size_t>(n);
  }
  return total == sizeof(child_errno) ? child_errno : 0;
}

} // namespace

struct Process::Impl {
  pid_t pid = -1; /* Kept unreaped until Kill, so the group id cannot be reused. */
  Fd output;
  std::string pending;
  std::optional<i32> code;

  ~Impl() { Kill(); }

  /* Moves what the pipe holds now into pending; never blocks. */
  bool Drain() {
    char buffer[4096];
    std::size_t total = 0;
    /* Bounded, so that a program that never stops writing cannot hold the caller. */
    while (output.value >= 0 && total < (1u << 20)) {
      const ssize_t length = read(output.value, buffer, sizeof(buffer));
      if (length > 0) {
        pending.append(buffer, static_cast<std::size_t>(length));
        total += static_cast<std::size_t>(length);
      } else if (length == 0) {
        output.Reset();
      } else if (errno != EINTR) {
        break;
      }
    }
    return total != 0;
  }

  /* False while running; records the exit code without reaping. */
  bool Poll(int options) {
    if (code || pid < 0)
      return code.has_value();
    siginfo_t info{};
    int result = 0;
    do
      result = waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOWAIT | options);
    while (result != 0 && errno == EINTR);
    if (result != 0 || info.si_pid == 0)
      return false;
    code = info.si_code == CLD_EXITED ? info.si_status : 128 + info.si_status;
    return true;
  }

  void Kill() {
    if (pid < 0)
      return;
    kill(-pid, SIGKILL);
    Poll(0);
    while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
    }
    pid = -1;
  }
};

Process::Process(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
Process::Process(Process &&) noexcept = default;
Process &Process::operator=(Process &&) noexcept = default;
Process::~Process() = default;

Result<Process> Process::Start(const ProcessDesc &desc) {
  const auto has_nul = [](const std::string &text) { return text.find('\0') != std::string::npos; };
  bool nul = has_nul(desc.program) || has_nul(desc.working_directory);
  for (const std::string &arg : desc.args)
    nul = nul || has_nul(arg);
  if (nul)
    return Fail(ErrorCategory::InvalidArgument, "process text contains NUL");
  const auto dot = desc.program.rfind('.');
  if (dot != std::string::npos) {
    std::string extension = desc.program.substr(dot);
    for (char &c : extension)
      c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if (extension == ".bat" || extension == ".cmd")
      return Fail(ErrorCategory::InvalidArgument, "batch files cannot be started");
  }
  std::error_code error;
  std::string program = desc.program;
  if (!desc.working_directory.empty()) {
    if (!std::filesystem::is_directory(desc.working_directory, error))
      return Fail(ErrorCategory::IoFailure, "no such directory: " + desc.working_directory);
    /* The child changes directory first; keep a relative path relative to the caller. */
    if (program.find('/') != std::string::npos)
      program = std::filesystem::absolute(program, error).string();
  }

  auto impl = std::make_unique<Impl>();
  Fd write_end;
  if (desc.capture_output) {
    int ends[2] = {-1, -1};
#if defined(MOSAIC_PLATFORM_MACOS)
    if (pipe(ends) != 0)
      return OsFail("cannot create a pipe", errno);
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    fcntl(ends[1], F_SETFD, FD_CLOEXEC);
#else
    if (pipe2(ends, O_CLOEXEC) != 0)
      return OsFail("cannot create a pipe", errno);
#endif
    impl->output.value = ends[0];
    write_end.value = ends[1];
    if (fcntl(ends[0], F_SETFL, O_NONBLOCK) != 0)
      return OsFail("cannot set up a pipe", errno);
  }
  pid_t pid = -1;
  const int code = Spawn(pid, program, desc.args, desc.working_directory, write_end.value);
  if (code != 0)
    return OsFail("cannot start " + desc.program, code);
  impl->pid = pid;
  return Process(std::move(impl));
}

std::string Process::ReadOutput() {
  if (!impl_)
    return {};
  impl_->Drain();
  return std::exchange(impl_->pending, {});
}

std::optional<i32> Process::TryWait() {
  if (!impl_)
    return std::nullopt;
  impl_->Poll(WNOHANG);
  return impl_->code;
}

i32 Process::Wait() {
  if (!impl_)
    return -1;
  while (impl_->output.value >= 0 && !impl_->Poll(WNOHANG)) {
    if (!impl_->Drain()) {
      pollfd entry{impl_->output.value, POLLIN, 0};
      (void)poll(&entry, 1, 5);
    }
  }
  impl_->Poll(0);
  return impl_->code.value_or(-1);
}

void Process::Terminate() {
  if (!impl_)
    return;
  impl_->Drain();
  impl_->Kill();
}

VoidResult LaunchDetached(const ProcessDesc &desc) {
  const auto has_nul = [](const std::string &text) { return text.find('\0') != std::string::npos; };
  bool nul = has_nul(desc.program) || has_nul(desc.working_directory);
  for (const std::string &arg : desc.args)
    nul = nul || has_nul(arg);
  if (nul)
    return Fail(ErrorCategory::InvalidArgument, "process text contains NUL");
  const auto dot = desc.program.rfind('.');
  if (dot != std::string::npos) {
    std::string extension = desc.program.substr(dot);
    for (char &c : extension)
      c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if (extension == ".bat" || extension == ".cmd")
      return Fail(ErrorCategory::InvalidArgument, "batch files cannot be started");
  }
  std::error_code error;
  std::string program = desc.program;
  if (!desc.working_directory.empty()) {
    if (!std::filesystem::is_directory(desc.working_directory, error))
      return Fail(ErrorCategory::IoFailure, "no such directory: " + desc.working_directory);
    if (program.find('/') != std::string::npos)
      program = std::filesystem::absolute(program, error).string();
  }
  const int code = SpawnDetached(program, desc.args, desc.working_directory);
  if (code != 0)
    return OsFail("cannot start " + desc.program, code);
  return {};
}

VoidResult ShowInFileManager(std::string_view path) {
  namespace fs = std::filesystem;
  std::error_code error;
  fs::path target = fs::absolute(fs::path(path), error);
  if (error || !fs::exists(target, error))
    return Fail(ErrorCategory::FileNotFound, "no such path: " + std::string(path));
#if defined(MOSAIC_PLATFORM_MACOS)
  const std::string program = "open";
  const std::vector<std::string> args = fs::is_directory(target, error)
                                            ? std::vector<std::string>{target.string()}
                                            : std::vector<std::string>{"-R", target.string()};
#else
  if (!fs::is_directory(target, error))
    target = target.parent_path();
  const std::string program = "xdg-open";
  const std::vector<std::string> args{target.string()};
#endif
  const int code = SpawnDetached(program, args, {});
  if (code != 0)
    return OsFail("cannot start " + program, code);
  return {};
}

} /* namespace mosaic::platform */

#endif
