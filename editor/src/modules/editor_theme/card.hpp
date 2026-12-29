#pragma once

#include <string>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

struct ThemeTokens;

/// A modal card with a title that slides in and fades out, `width` wide at a UI scale of 1. Call
/// every frame, outside any window, and EndCard when it returns true.
[[nodiscard]] bool BeginCard(const ThemeTokens &theme, const char *popup, bool wanted,
                             const std::string &title, f32 width = 420.0f);
/// `close` once the card is no longer wanted.
void EndCard(bool close);

} // namespace mosaic::editor
