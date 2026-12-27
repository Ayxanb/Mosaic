#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::ui {

/// Resolved style rule for a named `style_class`. Every field is optional so partial rules and
/// RFC 7396 merge patches only override explicitly specified properties.
struct UIStyleRule {
  std::optional<glm::vec4> bg_color;
  std::optional<glm::vec4> border_color;
  std::optional<glm::vec4> text_color;
  std::optional<glm::vec4> normal_color;
  std::optional<glm::vec4> hover_color;
  std::optional<glm::vec4> press_color;
  std::optional<glm::vec4> check_color;
  std::optional<glm::vec4> track_color;
  std::optional<glm::vec4> fill_color;
  std::optional<glm::vec4> thumb_color;
  std::optional<f32> font_size;
  std::optional<f32> border;
  std::optional<f32> nine_slice;
  std::optional<f32> spacing;
  std::optional<f32> h_spacing;
  std::optional<f32> v_spacing;
  std::optional<f32> wheel_step_px;
  std::optional<glm::vec2> size_px;
  std::optional<glm::vec4> padding;
  std::optional<std::string> font_path;
  std::optional<std::string> texture_path;
};

/// Data-driven UI stylesheet loaded from Pack #0 JSON and layered via RFC 7396 JSON Merge Patch.
/// Starts completely empty (zero hardcoded theme colors or sizes).
class MOSAIC_UI_API UIStyleSheet {
public:
  UIStyleSheet() = default;

  /// Parses a Pack #0 base stylesheet JSON document with optional `"tokens"` and `"classes"`.
  [[nodiscard]] VoidResult LoadJson(std::string_view json_text);

  /// Applies an RFC 7396 JSON Merge Patch (e.g. from a mod or skin pack) onto the current
  /// stylesheet and re-resolves all tokens and class rules.
  [[nodiscard]] VoidResult ApplyMergePatch(std::string_view patch_json_text);

  /// Resolves a class name (including `"extends"` inheritance and `"$token"` references).
  [[nodiscard]] std::optional<UIStyleRule> ResolveClass(std::string_view style_class) const;

  /// Applies matching style rules to UI widget components in `world`. When `overwrite_explicit` is
  /// false, non-zero authored widget values are preserved. Returns the count of updated entities.
  u32 ApplyToWorld(ecs::World &world, bool overwrite_explicit = false) const;

  /// Returns the canonical merged JSON document.
  [[nodiscard]] const std::string &ToJson() const noexcept { return raw_json_; }

  /// True when no classes or tokens are loaded.
  [[nodiscard]] bool Empty() const noexcept { return resolved_classes_.empty(); }

  void Clear() noexcept;

private:
  std::string raw_json_ = "{}";
  std::unordered_map<std::string, UIStyleRule> resolved_classes_;
};

} // namespace mosaic::ui
