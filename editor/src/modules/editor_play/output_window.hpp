#pragma once

#include <optional>
#include <span>
#include <string>

#include <mosaic/base/defines.hpp>

#include "modules/editor_play/output_log.hpp"

struct ImFont;

namespace mosaic::editor {

struct ThemeTokens;

/// The floating panel "output" with what a build wrote. It follows the end unless the user has
/// scrolled up. Lives in an ImGui frame.
class OutputWindow {
public:
  /// `mono` may be null: the default font is used then. `directories` are what relative paths in
  /// the lines may be relative to. Returns the place of a line that was clicked, with a file that
  /// exists.
  [[nodiscard]] std::optional<SourcePlace> Draw(const ThemeTokens &theme, ImFont *mono,
                                                OutputLog &log,
                                                std::span<const std::string> directories);
  void SetOpen(bool open) noexcept { open_ = open; }
  [[nodiscard]] bool IsOpen() const noexcept { return open_; }

private:
  bool open_ = false;
  bool follow_ = true;
  u64 revision_ = 0u; ///< Of the lines drawn last.
};

} // namespace mosaic::editor
