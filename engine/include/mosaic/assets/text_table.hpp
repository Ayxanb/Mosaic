#pragma once

#include <initializer_list>
#include <string>
#include <string_view>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>

namespace mosaic::assets {

/// The game's text in one language. Each language is a flat object of UTF-8 strings in
/// `lang/<language>.json`, for example {"menu.quit": "Quit"}. Every mounted pack can patch it or
/// add a new language.
class TextTable {
public:
  /// Reads `language` over `fallback`, whose text stands in for what is not translated yet. Fails
  /// if either file is missing or malformed, or names a value that is not a string.
  [[nodiscard]] MOSAIC_ASSETS_API static Result<TextTable>
  Load(const Assets &assets, std::string_view language, std::string_view fallback = "en");

  /// The text, or the key itself so that a missing text shows on screen.
  [[nodiscard]] MOSAIC_ASSETS_API std::string Get(std::string_view key) const;
  /// Get with {0} to {9} replaced by `args`. A translation may reorder or repeat them; a number
  /// without an argument stays as written.
  [[nodiscard]] MOSAIC_ASSETS_API std::string
  Format(std::string_view key, std::initializer_list<std::string_view> args) const;

private:
  base::StringMap<std::string> texts_;
};

} // namespace mosaic::assets
