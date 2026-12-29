#include "file_io.hpp"

#include <chrono>
#include <fstream>
#include <string>
#include <system_error>

#include <mosaic/platform/filesystem.hpp>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace mosaic::cook {

Result<std::vector<u8>> ReadFileBytes(const fs::path &path) {
  /* POSIX opens a directory as a stream and reports a size of 2^63 - 1 for it. */
  std::error_code ec;
  std::ifstream in;
  if (fs::is_regular_file(path, ec)) {
    in.open(path, std::ios::binary | std::ios::ate);
  }
  if (!in.is_open()) {
    return std::unexpected(
        Error{ErrorCategory::IoFailure, "Failed to open file for reading: " + path.string()});
  }
  const std::streampos end_pos = in.tellg();
  if (end_pos < 0) {
    return std::unexpected(
        Error{ErrorCategory::IoFailure, "Failed to determine file size: " + path.string()});
  }
  std::vector<u8> out(static_cast<std::size_t>(end_pos));
  in.seekg(0, std::ios::beg);
  if (!out.empty() &&
      !in.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(out.size()))) {
    return std::unexpected(
        Error{ErrorCategory::IoFailure, "Failed to read file bytes: " + path.string()});
  }
  return out;
}

VoidResult CreateParentDirs(const fs::path &path) {
  if (!path.has_parent_path()) {
    return {};
  }
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  if (ec) {
    return std::unexpected(Error{ErrorCategory::IoFailure,
                                 "Failed to create output parent directory: " + ec.message()});
  }
  return {};
}

fs::path MakeSiblingTempPath(const fs::path &target, std::string_view tag) {
#ifdef _WIN32
  const auto pid = static_cast<u64>(GetCurrentProcessId());
#else
  const auto pid = static_cast<u64>(getpid());
#endif
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const std::string filename = target.filename().string() + "." + std::string(tag) + "." +
                               std::to_string(pid) + "." + std::to_string(stamp) + ".tmp";
  return target.has_parent_path() ? (target.parent_path() / filename) : fs::path(filename);
}

VoidResult RenameOver(const fs::path &temp_path, const fs::path &dest_path) {
  std::error_code ec;
  fs::rename(temp_path, dest_path, ec);
  if (ec) {
    return std::unexpected(
        Error{ErrorCategory::IoFailure, "Failed to rename '" + temp_path.string() + "' to '" +
                                            dest_path.string() + "': " + ec.message()});
  }
  return {};
}

VoidResult WriteFileAtomic(const fs::path &dest_path, std::span<const u8> data) {
  MOSAIC_TRY(CreateParentDirs(dest_path));
  return platform::fs::WriteFileAtomic(dest_path, std::as_bytes(data));
}

VoidResult WriteTextAtomic(const fs::path &dest_path, std::string_view text) {
  return WriteFileAtomic(
      dest_path, std::span<const u8>{reinterpret_cast<const u8 *>(text.data()), text.size()});
}

} /* namespace mosaic::cook */
