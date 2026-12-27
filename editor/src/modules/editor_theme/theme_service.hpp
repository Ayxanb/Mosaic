#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::editor {

/// A theme file found in the content.
struct ThemeEntry {
  std::string id{}; ///< File name without extension, such as "twilight".
  std::string name{};
};

/// The active theme. Loads themes/<id>.json with the patches of every mounted mod, reloads it when
/// a file changes on disk, and blends to the new values. Main thread only.
class ThemeService {
public:
  static constexpr f32 kTransitionSeconds = 0.15f;

  /// `assets` must outlive the service. Fails when the theme cannot be loaded.
  [[nodiscard]] static Result<std::unique_ptr<ThemeService>> Create(const Assets &assets,
                                                                    std::string_view theme_id);
  ThemeService(const ThemeService &) = delete;
  ThemeService &operator=(const ThemeService &) = delete;
  ~ThemeService();

  /// The values to draw with this frame, part way through a transition if one is running.
  [[nodiscard]] const ThemeTokens &Current() const noexcept;
  /// The values Current() is heading for.
  [[nodiscard]] const ThemeTokens &Target() const noexcept;
  /// The theme file or the preview, without the gradient override.
  [[nodiscard]] const ThemeTokens &Loaded() const noexcept;
  [[nodiscard]] const std::string &ActiveId() const noexcept;
  /// Sorted by name.
  [[nodiscard]] std::vector<ThemeEntry> Available() const;

  /// Starts a transition to another theme. On failure the current one stays.
  [[nodiscard]] VoidResult SetTheme(std::string_view theme_id);
  /// Replaces the theme's gradient, for example with that of a workspace; empty restores it.
  void SetGradientOverride(std::optional<ThemeGradient> gradient);
  /// Sets the target directly, without a file. The next SetTheme or reload replaces it.
  void SetPreview(const ThemeTokens &tokens);

  /// Reloads when a watched directory changes. A theme that no longer parses is reported through
  /// LastError() and the current one stays. Fails when the directory cannot be watched.
  [[nodiscard]] VoidResult WatchDirectory(std::string_view directory);
  /// Reads the active theme again now, for example after mounting a mod.
  [[nodiscard]] VoidResult Reload();
  /// The error of the last failed reload; empty after a successful one.
  [[nodiscard]] const std::string &LastError() const noexcept;

  /// Advances the transition and applies pending file changes. Returns true when Current() changed.
  bool Update(f32 delta_seconds);

private:
  struct Impl;
  explicit ThemeService(std::unique_ptr<Impl> impl) noexcept;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::editor
