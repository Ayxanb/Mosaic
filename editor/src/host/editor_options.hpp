#pragma once

#include <string>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::editor {

struct EditorOptions {
  static constexpr f32 kMinUiScale = 0.5f;
  static constexpr f32 kMaxUiScale = 4.0f;

  std::string project{}; ///< UTF-8 directory; empty opens none.
  std::string theme{};   ///< Id; empty is the one the user chose last.
  f32 ui_scale = 0.0f;   ///< 0 follows the scale of the window's display.
  bool vsync = true;
  bool gpu_validation = false;
};

/// Reads the editor's own options and ignores the others. Fails with InvalidArgument on a missing
/// value or a scale outside the allowed range.
[[nodiscard]] Result<EditorOptions> ParseEditorOptions(int argc, const char *const *argv);

} // namespace mosaic::editor
