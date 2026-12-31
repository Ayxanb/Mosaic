#pragma once

#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/theme_tokens.hpp"
#include "modules/editor_theme_studio/theme_colors.hpp"
#include "modules/editor_theme_studio/theme_library.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

class FileDialogs;
class UnsavedChanges;

/// The window to choose a theme and to change it, which the whole editor follows at once. Main
/// thread only.
class ThemeStudio {
public:
  static constexpr const char *kDocument = "theme"; ///< Its id among the UnsavedChanges.

  struct Services {
    App &app; ///< Notices are posted if it has Notifications by then.
    ThemeService &theme;
    UnsavedChanges &unsaved;
    FileDialogs *dialogs = nullptr; ///< Without it nothing can be exported or added.
  };
  /// `state_directory` keeps which theme was chosen; empty keeps nothing.
  ThemeStudio(const Services &services, ThemeLibrary library, std::string state_directory);

  void Toggle() noexcept { open_ = !open_; }
  [[nodiscard]] bool IsOpen() const noexcept { return open_; }
  /// Call in every frame: changes that are not saved stay in effect while the window is closed.
  void Draw();

  /// The theme as it is edited.
  [[nodiscard]] const ThemeTokens &Tokens() const noexcept;
  [[nodiscard]] bool IsDirty() const noexcept { return draft_.has_value(); }
  /// Changes the theme until it is saved or reverted. A theme that was not made here gets another
  /// name with the first change, because it is saved as a new one.
  void Edit(ThemeTokens tokens);
  void Revert();
  [[nodiscard]] VoidResult Save();
  [[nodiscard]] VoidResult Export(const std::string &file) const;
  /// Asks about unsaved changes first.
  void Choose(std::string theme_id);

private:
  void DrawHeader();
  void DrawThemeList();
  void DrawGradient(ThemeTokens &tokens);
  void DrawField(ThemeGradient &gradient);
  void DrawBackdrop(ThemeTokens &tokens);
  void DrawShape(ThemeTokens &tokens);
  void DrawColors(ThemeTokens &tokens);
  void DrawButtons();

  void Heading(const char *title) const;
  /// Starts a row with a label; the next item takes the rest of its width.
  void Label(const char *label) const;
  /// The slider shows `value * unit`, and `low` and `high` are in what it shows. Returns whether
  /// it was moved.
  bool Slider(const char *label, f32 &value, f32 low, f32 high, const char *format,
              f32 unit = 1.0f) const;
  void Color(const char *label, glm::vec4 &color, bool with_alpha = false) const;

  void AddFromFile();
  void ExportToFile();
  [[nodiscard]] VoidResult Activate(const std::string &theme_id);
  void Report(const char *title, const VoidResult &result) const;
  /// Not rounded to whole pixels, unlike the shared Px().
  [[nodiscard]] f32 Px(f32 length) const noexcept { return length * scale_; }
  Services services_;
  ThemeLibrary library_;
  std::string state_directory_{};
  std::optional<ThemeTokens> draft_{};
  bool open_ = false;
  f32 scale_ = 1.0f;
  u32 stop_ = 0u;                    // the selected one
  std::optional<FieldColor> held_{}; // of the stop being dragged: a grey keeps no hue
  std::vector<ThemeEntry> themes_{}; // as of when the list was opened
};

} // namespace mosaic::editor
