#include <mosaic/platform/filesystem.hpp>

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <new>
#include <system_error>
#include <vector>

#if defined(MOSAIC_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000002 /* Windows 10 1607, for FileRenameInfoEx */
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mosaic::platform::fs {

namespace {
/* Set at mount / cleared at unmount on the main thread; readers may run on job
   threads, so the pointer swap itself must be atomic. */
std::atomic<ReadOverlayFn> g_read_overlay{nullptr};

[[nodiscard]] std::filesystem::path ToNative(const PathArg &path) {
  return PathFromUtf8<std::filesystem::path>(path.Utf8());
}

[[nodiscard]] std::string Utf8(const std::filesystem::path &path) {
  return std::string(PathArg(path).Utf8());
}

} /* namespace */

void SetReadOverlay(ReadOverlayFn fn) { g_read_overlay.store(fn, std::memory_order_release); }

namespace {

template <typename Container>
VoidResult ReadStreamInto(const std::filesystem::path &path, Container *out) {
  /* POSIX opens a directory as a stream and reports a size of 2^63 - 1 for it. */
  std::error_code ec;
  std::ifstream f;
  if (std::filesystem::is_regular_file(path, ec))
    f.open(path, std::ios::binary | std::ios::ate);
  if (!f.is_open()) {
    return std::unexpected(Error(ErrorCategory::FileNotFound, "cannot open '" + Utf8(path) + "'"));
  }
  const auto size = f.tellg();
  if (size < 0) {
    return std::unexpected(
        Error(ErrorCategory::IoFailure, "tellg failed for '" + Utf8(path) + "'"));
  }
  out->resize(static_cast<u64>(size));
  f.seekg(0);
  f.read(reinterpret_cast<char *>(out->data()), size);
  if (!f) {
    out->clear();
    return std::unexpected(Error(ErrorCategory::IoFailure, "read failed for '" + Utf8(path) + "'"));
  }
  return {};
}

} /* namespace */

VoidResult ReadFile(PathArg path, std::vector<std::byte> *out) {
  if (!out)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Null output buffer"});
  if (ReadOverlayFn overlay = g_read_overlay.load(std::memory_order_acquire))
    if (overlay(path.Utf8(), out))
      return {};
  return ReadStreamInto(ToNative(path), out);
}

VoidResult ReadTextFile(PathArg path, std::string *out) {
  if (!out)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Null output buffer"});
  /* With an overlay active the bytes may live in an archive - route through
     ReadFile so packed text (JSON, .gproject, shaders) resolves too. */
  if (g_read_overlay.load(std::memory_order_acquire)) {
    std::vector<std::byte> bytes;
    if (VoidResult r = ReadFile(path, &bytes); !r)
      return r;
    out->assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    return {};
  }
  /* Binary, not text mode: avoid Windows "\r\n" -> "\n" tellg/read size
   * mismatch. */
  return ReadStreamInto(ToNative(path), out);
}

namespace {

VoidResult WriteNative(const std::filesystem::path &path, std::span<const std::byte> data) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f.is_open()) {
    return std::unexpected(
        Error(ErrorCategory::IoFailure, "cannot open '" + Utf8(path) + "' for writing"));
  }
  f.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
  f.close(); /* a full disk may only show when the buffer is flushed */
  if (!f) {
    return std::unexpected(
        Error(ErrorCategory::IoFailure, "write failed for '" + Utf8(path) + "'"));
  }
  return {};
}

#if defined(MOSAIC_PLATFORM_WINDOWS)
/* Renames the open file `tmp` over `path`. MoveFileEx refuses to replace a file that is open or
   that another rename is replacing; the POSIX rename does neither, but only NTFS has it. */
DWORD TryReplace(HANDLE file, const std::filesystem::path &tmp, const std::filesystem::path &path) {
  const std::wstring &name = path.native();
  const size_t name_bytes = name.size() * sizeof(wchar_t);
  std::vector<std::byte> storage(sizeof(FILE_RENAME_INFO) + name_bytes);
  auto *info = ::new (storage.data()) FILE_RENAME_INFO{};
  info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
  info->FileNameLength = static_cast<DWORD>(name_bytes);
  std::memcpy(storage.data() + offsetof(FILE_RENAME_INFO, FileName), name.data(), name_bytes);

  static std::mutex rename_mutex; /* NTFS still refuses some renames onto one name at a time */
  std::lock_guard lock(rename_mutex);
  if (::SetFileInformationByHandle(file, FileRenameInfoEx, info,
                                   static_cast<DWORD>(storage.size())))
    return ERROR_SUCCESS;
  const DWORD error = ::GetLastError();
  if (error != ERROR_INVALID_PARAMETER && error != ERROR_NOT_SUPPORTED &&
      error != ERROR_INVALID_FUNCTION)
    return error;
  return ::MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) ? ERROR_SUCCESS
                                                                             : ::GetLastError();
}

/* A virus scanner or an indexer may have the older file open for a moment without sharing its
   deletion, so a refusal is final only after half a second. */
DWORD ReplaceWithOpenFile(HANDLE file, const std::filesystem::path &tmp,
                          const std::filesystem::path &path) {
  constexpr DWORD kLongestWaitMs = 256u;
  DWORD error = TryReplace(file, tmp, path);
  for (DWORD wait_ms = 1u; wait_ms <= kLongestWaitMs &&
                           (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION);
       wait_ms *= 2u) {
    ::Sleep(wait_ms);
    error = TryReplace(file, tmp, path);
  }
  return error;
}
#endif

} /* namespace */

VoidResult WriteFile(PathArg path, std::span<const std::byte> data) {
  return WriteNative(ToNative(path), data);
}

VoidResult WriteTextFile(PathArg path, std::string_view text) {
  return WriteNative(ToNative(path), std::as_bytes(std::span{text.data(), text.size()}));
}

VoidResult WriteFileAtomic(PathArg path_arg, std::span<const std::byte> data) {
  static std::atomic<u64> g_atomic_write_seq{0u};

  const std::filesystem::path path = ToNative(path_arg);
  std::error_code dir_ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), dir_ec);
    if (dir_ec) {
      return std::unexpected(
          Error(ErrorCategory::IoFailure,
                "cannot create parent directory for '" + Utf8(path) + "': " + dir_ec.message()));
    }
  }

#if defined(MOSAIC_PLATFORM_WINDOWS)
  const unsigned long pid = static_cast<unsigned long>(::GetCurrentProcessId());
  std::filesystem::path tmp;
  HANDLE handle = INVALID_HANDLE_VALUE;
  for (int attempt = 0; attempt < 64; ++attempt) {
    const u64 seq = g_atomic_write_seq.fetch_add(1u, std::memory_order_relaxed);
    tmp = path;
    tmp += "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
    handle = ::CreateFileW(tmp.c_str(), GENERIC_WRITE | DELETE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE)
      break;
    if (::GetLastError() != ERROR_FILE_EXISTS) {
      return std::unexpected(
          Error(ErrorCategory::IoFailure, "cannot create temp file '" + Utf8(tmp) + "'"));
    }
  }
  if (handle == INVALID_HANDLE_VALUE) {
    return std::unexpected(Error(ErrorCategory::IoFailure,
                                 "cannot allocate unique temp file for '" + Utf8(path) + "'"));
  }

  const auto fail_win = [&](std::string msg) -> VoidResult {
    if (handle != INVALID_HANDLE_VALUE) {
      ::CloseHandle(handle);
      handle = INVALID_HANDLE_VALUE;
    }
    ::DeleteFileW(tmp.c_str());
    return std::unexpected(Error(ErrorCategory::IoFailure, std::move(msg)));
  };

  const u8 *ptr = reinterpret_cast<const u8 *>(data.data());
  size_t remaining = data.size();
  while (remaining > 0u) {
    const DWORD chunk =
        static_cast<DWORD>(remaining > static_cast<size_t>(std::numeric_limits<DWORD>::max())
                               ? static_cast<size_t>(std::numeric_limits<DWORD>::max())
                               : remaining);
    DWORD written = 0u;
    if (!::WriteFile(handle, ptr, chunk, &written, nullptr) || written == 0u) {
      return fail_win("write failed for '" + Utf8(tmp) + "'");
    }
    ptr += written;
    remaining -= static_cast<size_t>(written);
  }
  if (!::FlushFileBuffers(handle)) {
    return fail_win("FlushFileBuffers failed for '" + Utf8(tmp) + "'");
  }
  if (const DWORD error = ReplaceWithOpenFile(handle, tmp, path); error != ERROR_SUCCESS) {
    return fail_win("rename '" + Utf8(tmp) + "' -> '" + Utf8(path) + "' failed with error " +
                    std::to_string(error));
  }
  ::CloseHandle(handle);
  return {};
#else
  const unsigned long pid = static_cast<unsigned long>(::getpid());
  std::filesystem::path tmp;
  int fd = -1;
  for (int attempt = 0; attempt < 64; ++attempt) {
    const u64 seq = g_atomic_write_seq.fetch_add(1u, std::memory_order_relaxed);
    tmp = path;
    tmp += "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
    fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd >= 0)
      break;
    if (errno != EEXIST) {
      return std::unexpected(
          Error(ErrorCategory::IoFailure,
                "cannot create temp file '" + Utf8(tmp) + "': " + std::strerror(errno)));
    }
  }
  if (fd < 0) {
    return std::unexpected(Error(ErrorCategory::IoFailure,
                                 "cannot allocate unique temp file for '" + Utf8(path) + "'"));
  }

  const auto fail_posix = [&](const std::string &what, int err) -> VoidResult {
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
    std::error_code rm_ec;
    std::filesystem::remove(tmp, rm_ec);
    return std::unexpected(
        Error(ErrorCategory::IoFailure, what + " '" + Utf8(tmp) + "': " + std::strerror(err)));
  };

  const char *ptr = reinterpret_cast<const char *>(data.data());
  size_t remaining = data.size();
  while (remaining > 0u) {
    const ssize_t n = ::write(fd, ptr, remaining);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return fail_posix("write failed for", errno);
    }
    if (n == 0) {
      return fail_posix("short write for", EIO);
    }
    ptr += n;
    remaining -= static_cast<size_t>(n);
  }

  int sync_rc = 0;
  do {
    sync_rc = ::fsync(fd);
  } while (sync_rc < 0 && errno == EINTR);
  if (sync_rc < 0 && errno != EINVAL && errno != EROFS && errno != ENOTSUP) {
    return fail_posix("fsync failed for", errno);
  }

  if (::close(fd) != 0) {
    const int err = errno;
    fd = -1;
    return fail_posix("close failed for", err);
  }
  fd = -1;

  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    const std::string reason = ec.message();
    std::filesystem::remove(tmp, ec);
    return std::unexpected(Error(ErrorCategory::IoFailure, "rename '" + Utf8(tmp) + "' -> '" +
                                                               Utf8(path) + "' failed: " + reason));
  }
  /* Keeps the rename through a power loss. The file is already in place, so where a directory
     cannot be synced the write still counts. */
  const std::filesystem::path parent = path.parent_path();
  fd = ::open(parent.empty() ? "." : parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd >= 0) {
    (void)::fsync(fd);
    ::close(fd);
  }
  return {};
#endif
}

bool Exists(PathArg path) {
  if (ReadOverlayFn overlay = g_read_overlay.load(std::memory_order_acquire))
    if (overlay(path.Utf8(), nullptr))
      return true;
  std::error_code ec;
  return std::filesystem::exists(ToNative(path), ec);
}

bool IsDirectory(PathArg path) {
  std::error_code ec;
  return std::filesystem::is_directory(ToNative(path), ec);
}

VoidResult CreateDirectories(PathArg path) {
  std::error_code ec;
  std::filesystem::create_directories(ToNative(path), ec);
  if (ec) {
    return std::unexpected(
        Error(ErrorCategory::IoFailure,
              "cannot create directory '" + std::string(path.Utf8()) + "': " + ec.message()));
  }
  return {};
}

i64 LastWriteTime(PathArg path) {
  std::error_code ec;
  const auto stamp = std::filesystem::last_write_time(ToNative(path), ec);
  return ec ? 0 : static_cast<i64>(stamp.time_since_epoch().count());
}

std::string UserDataDir(std::string_view app_name) {
  /* Titles become one path segment: drop separators and Windows-reserved characters. */
  std::string name = app_name.empty() ? std::string("Mosaic") : std::string(app_name);
  for (char &ch : name) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (u < 0x20u || std::string_view("<>:\"/\\|?*").find(ch) != std::string_view::npos)
      ch = '_';
  }
  while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
    name.pop_back();
  if (name.empty())
    name = "Mosaic";
  std::filesystem::path root;
#ifdef MOSAIC_PLATFORM_WINDOWS
  if (const wchar_t *local = _wgetenv(L"LOCALAPPDATA"); local != nullptr && *local != L'\0')
    root = std::filesystem::path(local);
#else
  if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg == '/')
    root = std::filesystem::path(xdg);
  else if (const char *home = std::getenv("HOME"); home != nullptr && *home != '\0')
    root = std::filesystem::path(home) / ".local" / "share";
#endif
  if (root.empty()) {
    std::error_code ec;
    root = std::filesystem::temp_directory_path(ec);
    if (ec)
      return {};
  }
  return Utf8(root / PathFromUtf8<std::filesystem::path>(name));
}

} /* namespace mosaic::platform::fs */
