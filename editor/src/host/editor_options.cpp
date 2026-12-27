#include "host/editor_options.hpp"

#include <charconv>
#include <format>
#include <string_view>

namespace mosaic::editor {

Result<EditorOptions> ParseEditorOptions(int argc, const char *const *argv) {
  EditorOptions options;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--no-vsync") {
      options.vsync = false;
      continue;
    }
    if (arg == "--gpu-validation") {
      options.gpu_validation = true;
      continue;
    }
    if (arg != "--project" && arg != "--theme" && arg != "--ui-scale")
      continue;
    if (i + 1 >= argc) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, std::format("{} needs a value", arg)});
    }
    const std::string_view value = argv[++i];
    if (arg == "--project") {
      options.project = value;
    } else if (arg == "--theme") {
      options.theme = value;
    } else {
      const auto [end, code] =
          std::from_chars(value.data(), value.data() + value.size(), options.ui_scale);
      // The comparison is written so that NaN fails it.
      const bool in_range = options.ui_scale >= EditorOptions::kMinUiScale &&
                            options.ui_scale <= EditorOptions::kMaxUiScale;
      if (code != std::errc{} || end != value.data() + value.size() || !in_range) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  std::format("--ui-scale must be a number from {} to {}, not '{}'",
                              EditorOptions::kMinUiScale, EditorOptions::kMaxUiScale, value)});
      }
    }
  }
  return options;
}

} // namespace mosaic::editor
