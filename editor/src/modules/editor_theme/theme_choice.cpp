#include "modules/editor_theme/theme_choice.hpp"

#include <format>
#include <span>

#include <mosaic/base/json.hpp>
#include <mosaic/platform/filesystem.hpp>

namespace mosaic::editor {

namespace {

[[nodiscard]] std::string File(std::string_view directory) {
  return std::format("{}/theme.json", directory);
}

} // namespace

std::string LoadThemeChoice(std::string_view directory) {
  std::string text;
  if (!directory.empty() && platform::fs::ReadTextFile(File(directory), &text)) {
    if (const auto document = JsonValue::Parse(text)) {
      if (const auto theme = document->Find("theme")) {
        if (const auto id = theme->AsString(); id && !id->empty())
          return std::string(*id);
      }
    }
  }
  return std::string(kDefaultTheme);
}

VoidResult SaveThemeChoice(std::string_view directory, std::string_view theme_id) {
  if (directory.empty())
    return {};
  // Set cannot fail on an object.
  JsonValue document = JsonValue::Object();
  (void)document.Set("theme", JsonValue(theme_id));
  const std::string text = document.Dump(2) + "\n";
  MOSAIC_TRY(platform::fs::CreateDirectories(directory));
  return platform::fs::WriteFileAtomic(File(directory), std::as_bytes(std::span(text)));
}

} // namespace mosaic::editor
