#pragma once

#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::cook {

[[nodiscard]] Result<std::vector<u8>> ReadFileBytes(const std::filesystem::path &path);

/* Creates the parent directory of path; a bare filename needs none. */
[[nodiscard]] VoidResult CreateParentDirs(const std::filesystem::path &path);

/* A unique temporary name in the same directory as target, so that renaming it over target never
 * crosses a filesystem boundary. */
[[nodiscard]] std::filesystem::path MakeSiblingTempPath(const std::filesystem::path &target,
                                                        std::string_view tag);

/* Renames temp_path over dest_path, replacing it in one step. */
[[nodiscard]] VoidResult RenameOver(const std::filesystem::path &temp_path,
                                    const std::filesystem::path &dest_path);

/* Writes through a sibling temporary file: dest_path holds either its old or its new content. */
[[nodiscard]] VoidResult WriteFileAtomic(const std::filesystem::path &dest_path,
                                         std::span<const u8> data);
[[nodiscard]] VoidResult WriteTextAtomic(const std::filesystem::path &dest_path,
                                         std::string_view text);

/* Removes the file on destruction unless path was cleared. */
struct ScopedFileCleanup {
  std::filesystem::path path;

  ScopedFileCleanup() = default;
  explicit ScopedFileCleanup(std::filesystem::path p) : path(std::move(p)) {}
  ScopedFileCleanup(const ScopedFileCleanup &) = delete;
  ScopedFileCleanup &operator=(const ScopedFileCleanup &) = delete;
  ~ScopedFileCleanup() {
    if (!path.empty()) {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }
  }
};

} /* namespace mosaic::cook */
