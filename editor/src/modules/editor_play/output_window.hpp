#pragma once

#include <mosaic/base/defines.hpp>

struct ImFont;

namespace mosaic::editor {

class OutputLog;
struct ThemeTokens;

/// The floating panel "output" with what a build wrote. It follows the end unless the user has
/// scrolled up. Lives in an ImGui frame.
class OutputWindow {
public:
  /// `mono` may be null: the default font is used then.
  void Draw(const ThemeTokens &theme, ImFont *mono, OutputLog &log);
  void SetOpen(bool open) noexcept { open_ = open; }
  [[nodiscard]] bool IsOpen() const noexcept { return open_; }

private:
  bool open_ = false;
  bool follow_ = true;
  u64 revision_ = 0u; ///< Of the lines drawn last.
};

} // namespace mosaic::editor
