#pragma once

// UTF-8 filesystem path vocabulary for public APIs, so public headers never
// include <filesystem>. Engine sources convert at the boundary with
// PathFromUtf8<std::filesystem::path>(arg.Utf8()).

#include <string>
#include <string_view>
#include <utility>

namespace mosaic {

/// Owning UTF-8 path parameter. Implicitly constructible from UTF-8 text and from
/// std::filesystem::path (any type exposing u8string()), which keeps non-ASCII paths lossless on
/// Windows. Take it by value.
class PathArg {
public:
  PathArg(const char *utf8) : utf8_(utf8 != nullptr ? utf8 : "") {}
  PathArg(std::string_view utf8) : utf8_(utf8) {}
  PathArg(std::string utf8) noexcept : utf8_(std::move(utf8)) {}

  template <typename Path>
    requires requires(const Path &path) { path.u8string(); }
  PathArg(const Path &path) {
    const auto u8 = path.u8string();
    utf8_.assign(u8.begin(), u8.end());
  }

  [[nodiscard]] std::string_view Utf8() const noexcept { return utf8_; }
  [[nodiscard]] bool Empty() const noexcept { return utf8_.empty(); }

private:
  std::string utf8_;
};

/// Builds a native path type (e.g. std::filesystem::path) from UTF-8 text.
template <typename Path> [[nodiscard]] Path PathFromUtf8(std::string_view utf8) {
  return Path(std::u8string(utf8.begin(), utf8.end()));
}

} // namespace mosaic
