#include "win_internal.hpp"
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/process.hpp>

#include <filesystem>
#include <utility>

#if MOSAIC_WINDOWS_TU
namespace mosaic::platform {

std::string GetExecutablePath() {
  std::wstring buffer(256, L'\0');
  constexpr DWORD maximum = 32768;
  while (buffer.size() <= maximum) {
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0)
      return {};
    if (length < buffer.size()) {
      buffer.resize(length);
      return std::string(PathArg(std::filesystem::path(buffer)).Utf8());
    }
    buffer.resize(buffer.size() * 2);
  }
  return {};
}

namespace {

struct Handle {
  HANDLE value = nullptr;
  Handle() = default;
  explicit Handle(HANDLE h) : value(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
  Handle(const Handle &) = delete;
  Handle &operator=(Handle &&other) noexcept {
    std::swap(value, other.value);
    return *this;
  }
  ~Handle() {
    if (value)
      CloseHandle(value);
  }
};

[[nodiscard]] std::unexpected<Error> Fail(ErrorCategory category, const std::string &what) {
  return std::unexpected(Error{category, what});
}

[[nodiscard]] std::unexpected<Error> OsFail(const std::string &what) {
  const DWORD code = GetLastError();
  const bool missing = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
  return Fail(missing ? ErrorCategory::FileNotFound : ErrorCategory::IoFailure,
              what + ": " + Win32ErrorText(code));
}

[[nodiscard]] Result<std::wstring> Wide(std::string_view text) {
  if (text.find('\0') != std::string_view::npos || text.size() > 32767u)
    return Fail(ErrorCategory::InvalidArgument, "process text is too long or contains NUL");
  if (text.empty())
    return std::wstring();
  const int size = static_cast<int>(text.size());
  const int length =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
  if (length <= 0)
    return Fail(ErrorCategory::InvalidArgument, "process text is not valid UTF-8");
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), size, wide.data(), length);
  return wide;
}

/* Quoting that the C runtime and CommandLineToArgvW read back unchanged. */
void AppendArg(std::wstring &command, std::wstring_view arg) {
  command += command.empty() ? L"\"" : L" \"";
  std::size_t backslashes = 0;
  for (const wchar_t c : arg) {
    if (c == L'"')
      command.append(backslashes + 1u, L'\\');
    backslashes = c == L'\\' ? backslashes + 1u : 0u;
    command += c;
  }
  command.append(backslashes, L'\\');
  command += L'"';
}

[[nodiscard]] Result<std::wstring> ResolveProgram(std::wstring program) {
  namespace fs = std::filesystem;
  /* Windows drops trailing dots and spaces, so "x.bat." still runs a batch file. */
  const std::wstring trimmed = program.substr(0, program.find_last_not_of(L". ") + 1u);
  if (trimmed.size() >= 4u) {
    const wchar_t *end = trimmed.c_str() + trimmed.size() - 4u;
    if (_wcsicmp(end, L".bat") == 0 || _wcsicmp(end, L".cmd") == 0)
      return Fail(ErrorCategory::InvalidArgument, "batch files cannot be started");
  }
  if (program.find_first_of(L"\\/:") != std::wstring::npos) {
    std::error_code error;
    fs::path path = fs::absolute(fs::path(program), error);
    if (!error && !fs::is_regular_file(path, error) && !path.has_extension())
      path += L".exe";
    if (!fs::is_regular_file(path, error))
      return Fail(ErrorCategory::FileNotFound, "program not found");
    return path.wstring();
  }
  std::wstring search(32767, L'\0');
  const DWORD length = GetEnvironmentVariableW(L"PATH", search.data(), 32767);
  search.resize(length < 32767u ? length : 0u);
  std::wstring found(32767, L'\0');
  const DWORD size = search.empty() ? 0u
                                    : SearchPathW(search.c_str(), program.c_str(), L".exe", 32767,
                                                  found.data(), nullptr);
  if (size == 0 || size >= 32767u)
    return Fail(ErrorCategory::FileNotFound, "program not found in PATH");
  found.resize(size);
  return found;
}

/* An inheritable copy of one of the caller's standard handles; empty if it has none. */
[[nodiscard]] Handle InheritedStd(DWORD which) {
  HANDLE copy = nullptr;
  const HANDLE source = GetStdHandle(which);
  if (source && source != INVALID_HANDLE_VALUE &&
      !DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &copy, 0, TRUE,
                       DUPLICATE_SAME_ACCESS))
    copy = nullptr;
  return Handle(copy);
}

/* CreateProcessW that inherits exactly the given standard handles and leaves the child suspended.
 */
[[nodiscard]] bool SpawnSuspended(const std::wstring &program, std::wstring &command,
                                  const wchar_t *directory, HANDLE in, HANDLE out, HANDLE err,
                                  DWORD flags, PROCESS_INFORMATION &info) {
  HANDLE handles[3] = {in};
  DWORD count = 1;
  if (out)
    handles[count++] = out;
  if (err && err != out)
    handles[count++] = err;

  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
  std::string storage(bytes, '\0');
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = in;
  startup.StartupInfo.hStdOutput = out;
  startup.StartupInfo.hStdError = err;
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes))
    return false;
  const bool created =
      UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                handles, count * sizeof(HANDLE), nullptr, nullptr) &&
      CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE,
                     flags | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, directory,
                     &startup.StartupInfo, &info);
  const DWORD failure = created ? ERROR_SUCCESS : GetLastError();
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  SetLastError(failure);
  return created;
}

} // namespace

struct Process::Impl {
  Handle job; /* KILL_ON_JOB_CLOSE: closing it ends the whole tree. */
  Handle process;
  Handle output;
  std::string pending;

  /* Moves what the pipe holds now into pending; never blocks. */
  bool Drain() {
    DWORD available = 0;
    if (!output.value || !PeekNamedPipe(output.value, nullptr, 0, nullptr, &available, nullptr) ||
        available == 0)
      return false;
    const std::size_t old = pending.size();
    pending.resize(old + available);
    DWORD read = 0;
    if (!ReadFile(output.value, pending.data() + old, available, &read, nullptr))
      read = 0;
    pending.resize(old + read);
    return read != 0;
  }
};

Process::Process(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
Process::Process(Process &&) noexcept = default;
Process &Process::operator=(Process &&) noexcept = default;
Process::~Process() = default;

Result<Process> Process::Start(const ProcessDesc &desc) {
  auto name = Wide(desc.program);
  if (!name)
    return std::unexpected(name.error());
  auto program = ResolveProgram(std::move(*name));
  if (!program)
    return std::unexpected(std::move(program.error()).WithContext(desc.program));
  auto directory = Wide(desc.working_directory);
  if (!directory)
    return std::unexpected(directory.error());
  std::wstring command;
  AppendArg(command, *program);
  for (const std::string &arg : desc.args) {
    auto wide = Wide(arg);
    if (!wide)
      return std::unexpected(wide.error());
    AppendArg(command, *wide);
  }

  auto impl = std::make_unique<Impl>();
  SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  const Handle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                 OPEN_EXISTING, 0, nullptr));
  if (!input.value)
    return OsFail("cannot open NUL");
  Handle out;
  Handle err;
  if (desc.capture_output) {
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    if (!CreatePipe(&read, &write, &inherit, 1u << 16))
      return OsFail("cannot create a pipe");
    impl->output = Handle(read);
    out = Handle(write);
    if (!SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0))
      return OsFail("cannot set up a pipe");
  } else {
    out = InheritedStd(STD_OUTPUT_HANDLE);
    err = InheritedStd(STD_ERROR_HANDLE);
  }

  impl->job = Handle(CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!impl->job.value ||
      !SetInformationJobObject(impl->job.value, JobObjectExtendedLimitInformation, &limits,
                               sizeof(limits)))
    return OsFail("cannot create a job object");

  PROCESS_INFORMATION info{};
  if (!SpawnSuspended(*program, command, directory->empty() ? nullptr : directory->c_str(),
                      input.value, out.value, desc.capture_output ? out.value : err.value,
                      desc.capture_output ? CREATE_NO_WINDOW : 0u, info))
    return OsFail("cannot start " + desc.program);
  impl->process = Handle(info.hProcess);
  const Handle thread(info.hThread);
  if (!AssignProcessToJobObject(impl->job.value, info.hProcess) ||
      ResumeThread(info.hThread) == static_cast<DWORD>(-1)) {
    auto failure = OsFail("cannot run " + desc.program);
    TerminateProcess(info.hProcess, 1);
    return failure;
  }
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
  DWORD code = 0;
  if (WaitForSingleObject(impl_->process.value, 0) != WAIT_OBJECT_0 ||
      !GetExitCodeProcess(impl_->process.value, &code))
    return std::nullopt;
  return static_cast<i32>(code);
}

i32 Process::Wait() {
  if (!impl_)
    return -1;
  for (;;) {
    const DWORD timeout = !impl_->output.value ? INFINITE : impl_->Drain() ? 0u : 5u;
    const DWORD state = WaitForSingleObject(impl_->process.value, timeout);
    if (state == WAIT_OBJECT_0)
      return TryWait().value_or(-1);
    if (state != WAIT_TIMEOUT)
      return -1;
  }
}

void Process::Terminate() {
  if (!impl_)
    return;
  TerminateJobObject(impl_->job.value, 1);
  WaitForSingleObject(impl_->process.value, INFINITE);
}

VoidResult LaunchDetached(const ProcessDesc &desc) {
  namespace fs = std::filesystem;
  auto name = Wide(desc.program);
  if (!name)
    return std::unexpected(name.error());
  auto program = ResolveProgram(std::move(*name));
  if (!program)
    return std::unexpected(std::move(program.error()).WithContext(desc.program));
  auto directory = Wide(desc.working_directory);
  if (!directory)
    return std::unexpected(directory.error());
  if (!directory->empty()) {
    std::error_code error;
    if (!fs::is_directory(fs::path(*directory), error))
      return Fail(ErrorCategory::IoFailure, "no such directory: " + desc.working_directory);
  }
  std::wstring command;
  AppendArg(command, *program);
  for (const std::string &arg : desc.args) {
    auto wide = Wide(arg);
    if (!wide)
      return std::unexpected(wide.error());
    AppendArg(command, *wide);
  }
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(program->c_str(), command.data(), nullptr, nullptr, FALSE,
                      CREATE_NEW_PROCESS_GROUP | CREATE_NEW_CONSOLE, nullptr,
                      directory->empty() ? nullptr : directory->c_str(), &startup, &info))
    return OsFail("cannot start " + desc.program);
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  return {};
}

VoidResult ShowInFileManager(std::string_view path) {
  namespace fs = std::filesystem;
  auto wide = Wide(path);
  if (!wide)
    return std::unexpected(wide.error());
  std::error_code error;
  fs::path target = fs::absolute(fs::path(*wide), error);
  if (error || !fs::exists(target, error) || wide->find(L'"') != std::wstring::npos)
    return Fail(ErrorCategory::FileNotFound, "no such path: " + std::string(path));
  wchar_t windows[MAX_PATH] = {};
  const UINT length = GetWindowsDirectoryW(windows, MAX_PATH);
  if (length == 0 || length >= MAX_PATH)
    return OsFail("cannot locate Explorer");
  const std::wstring explorer = std::wstring(windows) + L"\\explorer.exe";
  /* Explorer parses its own command line: the quotes go around the path only. */
  std::wstring command = L"\"" + explorer +
                         (fs::is_directory(target, error) ? L"\" \"" : L"\" /select,\"") +
                         target.make_preferred().wstring() + L"\"";
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(explorer.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                      nullptr, &startup, &info))
    return OsFail("cannot start Explorer");
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  return {};
}

} /* namespace mosaic::platform */
#endif
