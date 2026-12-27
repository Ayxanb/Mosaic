#pragma once

#include <string>
#include <string_view>

#include <mosaic/base/error.hpp>

namespace mosaic::editor {

inline constexpr std::string_view kDefaultTheme = "twilight";

/// The id of the theme that was chosen last, kept in a file of the UTF-8 directory. The default one
/// when none was, when the file cannot be read, or when the directory is empty.
[[nodiscard]] std::string LoadThemeChoice(std::string_view directory);
/// Creates the directory. Does nothing when it is empty.
[[nodiscard]] VoidResult SaveThemeChoice(std::string_view directory, std::string_view theme_id);

} // namespace mosaic::editor
