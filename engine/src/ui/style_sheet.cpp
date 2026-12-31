#include <mosaic/ui/style_sheet.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <unordered_set>

#include <mosaic/ui/components.hpp>
#include <mosaic_internal/bounded_json.hpp>

namespace mosaic::ui {

namespace {

constexpr u32 kMaxExtendsDepth = 32u;

/* "#rrggbb" or "#rrggbbaa". */
[[nodiscard]] std::optional<glm::vec4> ParseHexColor(std::string_view s) noexcept {
  if ((s.size() != 7u && s.size() != 9u) || s[0] != '#')
    return std::nullopt;
  std::array<u8, 4> rgba{0u, 0u, 0u, 255u};
  for (std::size_t i = 0u; i < s.size() / 2u; ++i) {
    const char *digits = s.data() + 1u + 2u * i;
    if (std::from_chars(digits, digits + 2, rgba[i], 16).ptr != digits + 2)
      return std::nullopt;
  }
  constexpr f32 kInv255 = 1.0f / 255.0f;
  return glm::vec4{static_cast<f32>(rgba[0]) * kInv255, static_cast<f32>(rgba[1]) * kInv255,
                   static_cast<f32>(rgba[2]) * kInv255, static_cast<f32>(rgba[3]) * kInv255};
}

[[nodiscard]] const nlohmann::json &ResolveToken(const nlohmann::json &val,
                                                 const nlohmann::json *tokens, u32 depth = 0u) {
  if (!tokens || !val.is_string() || depth > 8u)
    return val;
  const std::string &s = val.get_ref<const std::string &>();
  if (s.size() < 2u || s[0] != '$')
    return val;
  const auto it = tokens->find(s.substr(1u));
  return it == tokens->end() ? val : ResolveToken(*it, tokens, depth + 1u);
}

[[nodiscard]] std::optional<glm::vec4> ParseVec4(const nlohmann::json &v) {
  if (v.is_string())
    return ParseHexColor(v.get_ref<const std::string &>());
  if (!v.is_array() || (v.size() != 3u && v.size() != 4u) ||
      !std::ranges::all_of(v, [](const nlohmann::json &el) { return el.is_number(); }))
    return std::nullopt;
  const f32 w = v.size() == 4u ? v[3].get<f32>() : 1.0f;
  return glm::vec4{v[0].get<f32>(), v[1].get<f32>(), v[2].get<f32>(), w};
}

[[nodiscard]] std::optional<glm::vec2> ParseVec2(const nlohmann::json &v) {
  if (!v.is_array() || v.size() != 2u || !v[0].is_number() || !v[1].is_number())
    return std::nullopt;
  return glm::vec2{v[0].get<f32>(), v[1].get<f32>()};
}

[[nodiscard]] std::optional<f32> ParseFloat(const nlohmann::json &v) {
  return v.is_number() ? std::optional(v.get<f32>()) : std::nullopt;
}

[[nodiscard]] std::optional<std::string> ParseString(const nlohmann::json &v) {
  return v.is_string() ? std::optional(v.get<std::string>()) : std::nullopt;
}

/* Sets what `obj` gives; a value of the wrong type keeps what the rule has. */
void ApplyJsonRule(const nlohmann::json &obj, const nlohmann::json *tokens, UIStyleRule &rule) {
  const auto read = [&](const char *key, auto parse, auto &dst) {
    if (const auto it = obj.find(key); it != obj.end())
      if (auto value = parse(ResolveToken(*it, tokens)))
        dst = std::move(value);
  };

  read("bg_color", ParseVec4, rule.bg_color);
  read("border_color", ParseVec4, rule.border_color);
  read("text_color", ParseVec4, rule.text_color);
  read("normal_color", ParseVec4, rule.normal_color);
  read("hover_color", ParseVec4, rule.hover_color);
  read("press_color", ParseVec4, rule.press_color);
  read("check_color", ParseVec4, rule.check_color);
  read("track_color", ParseVec4, rule.track_color);
  read("fill_color", ParseVec4, rule.fill_color);
  read("thumb_color", ParseVec4, rule.thumb_color);
  read("font_size", ParseFloat, rule.font_size);
  read("border", ParseFloat, rule.border);
  read("nine_slice", ParseFloat, rule.nine_slice);
  read("spacing", ParseFloat, rule.spacing);
  read("h_spacing", ParseFloat, rule.h_spacing);
  read("v_spacing", ParseFloat, rule.v_spacing);
  read("wheel_step_px", ParseFloat, rule.wheel_step_px);
  read("size_px", ParseVec2, rule.size_px);
  read("padding", ParseVec4, rule.padding);
  read("font_path", ParseString, rule.font_path);
  read("texture_path", ParseString, rule.texture_path);
}

/* The depth limit also ends a chain of `extends` that loops. */
[[nodiscard]] UIStyleRule ResolveInheritedRule(const std::string &name,
                                               const nlohmann::json &classes,
                                               const nlohmann::json *tokens, u32 depth = 0u) {
  UIStyleRule rule{};
  const auto it = classes.find(name);
  if (depth >= kMaxExtendsDepth || it == classes.end() || !it->is_object())
    return rule;
  if (const auto ext = it->find("extends"); ext != it->end() && ext->is_string())
    rule = ResolveInheritedRule(ext->get_ref<const std::string &>(), classes, tokens, depth + 1u);
  ApplyJsonRule(*it, tokens, rule);
  return rule;
}

[[nodiscard]] VoidResult RebuildFromDom(const nlohmann::json &dom, std::string &raw_json_out,
                                        std::unordered_map<std::string, UIStyleRule> &classes_out) {
  if (!dom.is_object()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "UIStyleSheet root must be a JSON object"});
  }
  const nlohmann::json *tokens = nullptr;
  if (const auto it = dom.find("tokens"); it != dom.end()) {
    if (!it->is_object()) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "UIStyleSheet 'tokens' must be a JSON object"});
    }
    tokens = &(*it);
  }

  std::unordered_map<std::string, UIStyleRule> resolved;
  if (const auto it = dom.find("classes"); it != dom.end()) {
    if (!it->is_object()) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "UIStyleSheet 'classes' must be a JSON object"});
    }
    for (const auto &[name, rule] : it->items())
      if (rule.is_object())
        resolved.emplace(name, ResolveInheritedRule(name, *it, tokens));
  }

  raw_json_out = dom.dump();
  classes_out = std::move(resolved);
  return {};
}

} /* namespace */

VoidResult UIStyleSheet::LoadJson(std::string_view json_text) {
  nlohmann::json dom = detail::ParseBoundedJson(json_text);
  if (dom.is_discarded()) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, "UIStyleSheet: invalid JSON"});
  }
  return RebuildFromDom(dom, raw_json_, resolved_classes_);
}

VoidResult UIStyleSheet::ApplyMergePatch(std::string_view patch_json_text) {
  nlohmann::json base = detail::ParseBoundedJson(raw_json_);
  if (!base.is_object())
    base = nlohmann::json::object();

  nlohmann::json patch = detail::ParseBoundedJson(patch_json_text);
  if (patch.is_discarded()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "UIStyleSheet: invalid RFC 7396 merge patch JSON"});
  }
  base.merge_patch(patch);
  return RebuildFromDom(base, raw_json_, resolved_classes_);
}

std::optional<UIStyleRule> UIStyleSheet::ResolveClass(std::string_view style_class) const {
  if (style_class.empty())
    return std::nullopt;
  const auto it = resolved_classes_.find(std::string(style_class));
  if (it == resolved_classes_.end())
    return std::nullopt;
  return it->second;
}

u32 UIStyleSheet::ApplyToWorld(ecs::World &world, bool overwrite_explicit) const {
  if (resolved_classes_.empty())
    return 0u;

  std::unordered_set<u64> touched;
  /* Calls `assign(widget, rule)` for each widget whose class has a rule. */
  const auto style = [&](auto &&widgets, auto assign) {
    for (auto [e, widget] : widgets) {
      if (widget.style_class.empty())
        continue;
      const auto it = resolved_classes_.find(widget.style_class);
      if (it != resolved_classes_.end() && assign(widget, it->second))
        touched.insert((static_cast<u64>(e.version) << 32) | static_cast<u64>(e.index));
    }
  };
  /* Zero and an empty path mean "not authored". Returns whether `dst` was set. */
  const auto set = [overwrite_explicit]<typename T>(T &dst, const std::optional<T> &src) {
    if (!src || (!overwrite_explicit && dst != T{}))
      return false;
    dst = *src;
    return true;
  };
  const auto set_path = [overwrite_explicit](assets::AssetRef &dst,
                                             const std::optional<std::string> &src) {
    if (!src || (!overwrite_explicit && !dst.path.empty()))
      return false;
    dst.path = *src;
    return true;
  };

  style(world.View<ecs::PanelComponent>(), [&](auto &panel, const UIStyleRule &rule) {
    bool changed = set(panel.bg_color, rule.bg_color);
    changed |= set(panel.border_color, rule.border_color);
    changed |= set(panel.border, rule.border);
    changed |= set(panel.nine_slice, rule.nine_slice);
    changed |= set(panel.size_px, rule.size_px);
    changed |= set_path(panel.texture_path, rule.texture_path);
    return changed;
  });
  style(world.View<ecs::UIRectComponent>(), [&](auto &rect, const UIStyleRule &rule) {
    bool changed = set(rect.color, rule.bg_color);
    changed |= set(rect.size_px, rule.size_px);
    changed |= set_path(rect.texture_path, rule.texture_path);
    return changed;
  });
  style(world.View<ecs::TextComponent>(), [&](auto &text, const UIStyleRule &rule) {
    bool changed = set(text.color, rule.text_color);
    changed |= set(text.font_size, rule.font_size);
    changed |= set_path(text.font_path, rule.font_path);
    return changed;
  });
  style(world.View<ecs::ButtonComponent>(), [&](auto &button, const UIStyleRule &rule) {
    bool changed = set(button.normal_color, rule.normal_color);
    changed |= set(button.hover_color, rule.hover_color);
    changed |= set(button.press_color, rule.press_color);
    changed |= set(button.font_size, rule.font_size);
    changed |= set(button.size_px, rule.size_px);
    changed |= set_path(button.font_path, rule.font_path);
    return changed;
  });
  style(world.View<ecs::UICheckboxComponent>(), [&](auto &checkbox, const UIStyleRule &rule) {
    bool changed = set(checkbox.box_color, rule.bg_color);
    changed |= set(checkbox.check_color, rule.check_color);
    changed |= set(checkbox.size_px, rule.size_px);
    return changed;
  });
  style(world.View<ecs::UISliderComponent>(), [&](auto &slider, const UIStyleRule &rule) {
    bool changed = set(slider.track_color, rule.track_color);
    changed |= set(slider.fill_color, rule.fill_color);
    changed |= set(slider.thumb_color, rule.thumb_color);
    changed |= set(slider.size_px, rule.size_px);
    return changed;
  });
  style(world.View<ecs::UITextInputComponent>(), [&](auto &input, const UIStyleRule &rule) {
    bool changed = set(input.bg_color, rule.bg_color);
    changed |= set(input.text_color, rule.text_color);
    changed |= set(input.font_size, rule.font_size);
    changed |= set(input.size_px, rule.size_px);
    changed |= set_path(input.font_path, rule.font_path);
    return changed;
  });
  const auto set_spacing = [&](auto &box, const UIStyleRule &rule) {
    return set(box.spacing, rule.spacing);
  };
  style(world.View<ecs::UIVerticalBoxComponent>(), set_spacing);
  style(world.View<ecs::UIHorizontalBoxComponent>(), set_spacing);
  style(world.View<ecs::UIGridBoxComponent>(), [&](auto &grid, const UIStyleRule &rule) {
    bool changed = set(grid.h_spacing, rule.h_spacing);
    changed |= set(grid.v_spacing, rule.v_spacing);
    return changed;
  });
  style(world.View<ecs::UIScrollBoxComponent>(), [&](auto &scroll, const UIStyleRule &rule) {
    return set(scroll.wheel_step_px, rule.wheel_step_px);
  });
  return static_cast<u32>(touched.size());
}

void UIStyleSheet::Clear() noexcept {
  raw_json_ = "{}";
  resolved_classes_.clear();
}

} /* namespace mosaic::ui */
