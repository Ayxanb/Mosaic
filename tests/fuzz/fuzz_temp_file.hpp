#pragma once

/* Files for loaders that take a path. */

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace mosaic::fuzz {

/* A directory unique to this process, because several harnesses run at the same time. Removed at
   exit. */
class TempDir {
public:
  TempDir()
      : path_(std::filesystem::temp_directory_path() /
              ("mosaic_fuzz_" + std::to_string(std::random_device{}()))) {}
  TempDir(const TempDir &) = delete;
  TempDir &operator=(const TempDir &) = delete;
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  [[nodiscard]] const std::filesystem::path &Path() const noexcept { return path_; }

  /* `name` can have folders in front. */
  [[nodiscard]] std::filesystem::path Write(std::string_view name,
                                            std::span<const std::uint8_t> bytes) const {
    const std::filesystem::path file = path_ / name;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return file;
  }

private:
  std::filesystem::path path_;
};

} /* namespace mosaic::fuzz */
