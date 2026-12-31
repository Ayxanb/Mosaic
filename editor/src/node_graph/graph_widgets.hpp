#pragma once

#include <string_view>

#include <mosaic/base/defines.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic::editor {

/// The controls that the graph panels share.

/// A muted title above a group of fields.
void FieldHeading(const ThemeTokens &theme, f32 scale, std::string_view title);
/// Starts a row with a label; the next item takes the rest of its width.
void FieldLabel(const char *label);
/// A button without a background.
[[nodiscard]] bool QuietButton(const char *label, const char *tooltip = nullptr);

/// Moves `picked` through a list of `count` items with the arrow keys. True when Enter takes it;
/// it is in the list then.
[[nodiscard]] bool PickWithKeys(u32 &picked, u32 count);

} // namespace mosaic::editor
