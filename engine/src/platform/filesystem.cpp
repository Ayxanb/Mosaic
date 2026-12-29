#include <mosaic/platform/filesystem.hpp>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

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
    if (bytes.empty())
      out->clear();
    else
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

} /* namespace */

VoidResult WriteFile(PathArg path, std::span<const std::byte> data) {
  return WriteNative(ToNative(path), data);
}

VoidResult WriteTextFile(PathArg path, std::string_view text) {
  return WriteNative(ToNative(path), std::as_bytes(std::span{text.data(), text.size()}));
}

VoidResult WriteFileAtomic(PathArg path_arg, std::span<const std::byte> data) {
  const std::filesystem::path path = ToNative(path_arg);
  std::filesystem::path tmp = path;
  tmp += ".tmp";
  if (VoidResult r = WriteNative(tmp, data); !r) {
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    return r;
  }
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return std::unexpected(
        Error(ErrorCategory::IoFailure,
              "rename '" + Utf8(tmp) + "' -> '" + Utf8(path) + "' failed: " + ec.message()));
  }
  return {};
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
