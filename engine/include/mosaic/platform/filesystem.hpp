#pragma once

#include <cstddef>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/path_arg.hpp>

namespace mosaic::platform::fs {

/// Read overlay consulted by ReadFile/ReadTextFile/Exists before disk. Registered by the assets
/// layer when archives are mounted (dependency inversion - platform never includes assets); nullptr
/// restores pure-disk reads. Return true and fill `out` on a hit; false falls through to disk. A
/// null `out` is an existence probe - report the hit without reading. `path_utf8` is only valid for
/// the duration of the call.
using ReadOverlayFn = bool (*)(std::string_view path_utf8, std::vector<std::byte> *out);
MOSAIC_PLATFORM_API void SetReadOverlay(ReadOverlayFn fn);

/// Reads a whole file, from the overlay if it has it. Fails with FileNotFound when the path is not
/// a regular file that can be opened and IoFailure when reading fails. Failures are returned, never
/// logged.
[[nodiscard]] MOSAIC_PLATFORM_API VoidResult ReadFile(PathArg path, std::vector<std::byte> *out);

/// ReadFile into a string, without newline translation or UTF-8 validation.
[[nodiscard]] MOSAIC_PLATFORM_API VoidResult ReadTextFile(PathArg path, std::string *out);

/// Creates or truncates the file, creating parent directories. Fails with IoFailure and may leave a
/// partial file.
[[nodiscard]] MOSAIC_PLATFORM_API VoidResult WriteFile(PathArg path,
                                                       std::span<const std::byte> data);

/// Writes a temporary file next to the target, flushes it to the disk and renames it over the
/// target. Readers, and the disk after a power loss, have either the old or the new file. With
/// several writers of one path the last one wins. On Windows this fails if another program holds
/// the target open without sharing deletion for more than half a second.
[[nodiscard]] MOSAIC_PLATFORM_API VoidResult WriteFileAtomic(PathArg path,
                                                             std::span<const std::byte> data);

/// WriteFile for text, without newline translation.
[[nodiscard]] MOSAIC_PLATFORM_API VoidResult WriteTextFile(PathArg path, std::string_view text);

/// Create a directory and its missing parents; succeeds if it already exists.
[[nodiscard]] MOSAIC_PLATFORM_API VoidResult CreateDirectories(PathArg path);

/// Filesystem queries. All return sensible defaults on error and never throw. LastWriteTime returns
/// an opaque file-clock tick count, comparable only with other LastWriteTime results (0 when the
/// file is missing).
[[nodiscard]] MOSAIC_PLATFORM_API bool Exists(PathArg path);
[[nodiscard]] MOSAIC_PLATFORM_API bool IsDirectory(PathArg path);
[[nodiscard]] MOSAIC_PLATFORM_API i64 LastWriteTime(PathArg path);

/// Per-user writable data root for `app_name` as UTF-8, not created: `%LOCALAPPDATA%/<app>` on
/// Windows, `$XDG_DATA_HOME/<app>` or `~/.local/share/<app>` on POSIX, `<temp>/<app>` as the
/// fallback. Logs and crash dumps live in its "logs" and "crashes" subdirectories. Characters that
/// cannot appear in a path segment are replaced by '_'. Empty only if no candidate root exists.
[[nodiscard]] MOSAIC_PLATFORM_API std::string UserDataDir(std::string_view app_name);

} // namespace mosaic::platform::fs

namespace mosaic::platform {

/// Read a file as an array of T. Fails with ParseFailure when the size is not a multiple of
/// sizeof(T).
template <typename T> [[nodiscard]] VoidResult ReadFileAs(std::vector<T> *out, PathArg path) {
  static_assert(std::is_trivially_copyable_v<T>, "ReadFileAs<T>: T must be trivially copyable.");
  if (!out)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Null output buffer"});
  std::vector<std::byte> bytes;
  MOSAIC_TRY(fs::ReadFile(path, &bytes));
  if (bytes.size() % sizeof(T) != 0) {
    return std::unexpected(Error{ErrorCategory::ParseFailure,
                                 "'" + std::string(path.Utf8()) + "' holds " +
                                     std::to_string(bytes.size()) + " bytes, not a multiple of " +
                                     std::to_string(sizeof(T))});
  }
  out->resize(bytes.size() / sizeof(T));
  if (!bytes.empty())
    std::memcpy(out->data(), bytes.data(), bytes.size());
  return {};
}

} // namespace mosaic::platform
