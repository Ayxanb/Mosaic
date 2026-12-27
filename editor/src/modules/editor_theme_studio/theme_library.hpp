#pragma once

#include <string>
#include <string_view>

#include <mosaic/base/error.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::editor {

/// The themes the user made or added, as packs in the directory that the editor mounts its mods
/// from. A theme made here is a directory, because a mounted .zip cannot be written. Main thread
/// only.
class ThemeLibrary {
public:
  /// `content` holds the editor's content and must outlive the library.
  ThemeLibrary(Assets &content, std::string directory);

  /// Whether the theme was made here, so that Save can write over it.
  [[nodiscard]] bool IsOwn(std::string_view theme_id) const;

  /// Writes over the theme with this id, which must be an own one, or makes a new one from the name
  /// for an empty id. Returns its id, under which the content then has it.
  [[nodiscard]] Result<std::string> Save(const ThemeTokens &tokens, std::string_view theme_id = {});

  /// Writes a .zip that is a mod with this theme, for any editor's directory of mods.
  [[nodiscard]] static VoidResult Export(const ThemeTokens &tokens, std::string_view file);

  /// Copies the .zip of a mod with themes to the directory and mounts it. Returns the id of its
  /// first theme. On an error nothing is left behind.
  [[nodiscard]] Result<std::string> Add(std::string_view file);

private:
  Assets &content_;
  std::string directory_{};
};

/// An id for a theme from its name: lower case letters, digits and dashes, never empty.
[[nodiscard]] std::string ThemeIdOf(std::string_view name);

} // namespace mosaic::editor
