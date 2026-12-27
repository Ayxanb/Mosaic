#include <mosaic/ui/style_sheet.hpp>

#include <algorithm>
#include <cctype>
#include <unordered_set>

#include <mosaic/ui/components.hpp>
#include <mosaic_internal/bounded_json.hpp>

namespace mosaic::ui {

namespace {

constexpr u32 kMaxExtendsDepth = 32u;

void MergePatchInPlace(nlohmann::json &target, const nlohmann::json &patch) {
  if (!patch.is_object()) {
    target = patch;
    return;
  }
  if (!target.is_object()) {
    target = nlohmann::json::object();
  }
  for (auto it = patch.begin(); it != patch.end(); ++it) {
    if (it.value().is_null()) {
      target.erase(it.key());
    } else {
      MergePatchInPlace(target[it.key()], it.value());
    }
  }
}

[[nodiscard]] bool ParseHexByte(char hi, char lo, u8 &out) noexcept {
  auto nibble = [](char c) -> i32 {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
      return 10 + (c - 'A');
    return -1;
  };
  const i32 a = nibble(hi);
  const i32 b = nibble(lo);
  if (a < 0 || b < 0)
    return false;
  out = static_cast<u8>((a << 4) | b);
  return true;
}

[[nodiscard]] std::optional<glm::vec4> ParseHexColor(std::string_view s) noexcept {
  if (s.size() != 7u && s.size() != 9u)
    return std::nullopt;
  if (s[0] != '#')
    return std::nullopt;
  u8 r = 0u, g = 0u, b = 0u, a = 255u;
  if (!ParseHexByte(s[1], s[2], r) || !ParseHexByte(s[3], s[4], g) || !ParseHexByte(s[5], s[6], b))
    return std::nullopt;
  if (s.size() == 9u && !ParseHexByte(s[7], s[8], a))
    return std::nullopt;
  constexpr f32 kInv255 = 1.0f / 255.0f;
  return glm::vec4{static_cast<f32>(r) * kInv255, static_cast<f32>(g) * kInv255,
                   static_cast<f32>(b) * kInv255, static_cast<f32>(a) * kInv255};
}

[[nodiscard]] const nlohmann::json *ResolveToken(const nlohmann::json &val,
                                                 const nlohmann::json *tokens, u32 depth = 0u) {
  if (!tokens || !tokens->is_object() || !val.is_string() || depth > 8u)
    return &val;
  const std::string &s = val.get_ref<const std::string &>();
  if (s.size() < 2u || s[0] != '$')
    return &val;
  const auto it = tokens->find(s.substr(1u));
  if (it == tokens->end())
    return &val;
  return ResolveToken(*it, tokens, depth + 1u);
}

[[nodiscard]] std::optional<glm::vec4> ParseVec4(const nlohmann::json &raw,
                                                 const nlohmann::json *tokens) {
  const nlohmann::json *v = ResolveToken(raw, tokens);
  if (v->is_string())
    return ParseHexColor(v->get_ref<const std::string &>());
  if (v->is_array() && (v->size() == 3u || v->size() == 4u)) {
    for (const auto &el : *v) {
      if (!el.is_number())
        return std::nullopt;
    }
    const f32 a = (v->size() == 4u) ? (*v)[3].get<f32>() : 1.0f;
    return glm::vec4{(*v)[0].get<f32>(), (*v)[1].get<f32>(), (*v)[2].get<f32>(), a};
  }
  return std::nullopt;
}

[[nodiscard]] std::optional<glm::vec2> ParseVec2(const nlohmann::json &raw,
                                                 const nlohmann::json *tokens) {
  const nlohmann::json *v = ResolveToken(raw, tokens);
  if (v->is_array() && v->size() == 2u && (*v)[0].is_number() && (*v)[1].is_number()) {
    return glm::vec2{(*v)[0].get<f32>(), (*v)[1].get<f32>()};
  }
  return std::nullopt;
}

[[nodiscard]] std::optional<f32> ParseFloat(const nlohmann::json &raw,
                                            const nlohmann::json *tokens) {
  const nlohmann::json *v = ResolveToken(raw, tokens);
  if (v->is_number())
    return v->get<f32>();
  return std::nullopt;
}

[[nodiscard]] std::optional<std::string> ParseString(const nlohmann::json &raw,
                                                     const nlohmann::json *tokens) {
  const nlohmann::json *v = ResolveToken(raw, tokens);
  if (v->is_string())
    return v->get<std::string>();
  return std::nullopt;
}

void ApplyJsonRule(const nlohmann::json &obj, const nlohmann::json *tokens, UIStyleRule &rule) {
  if (!obj.is_object())
    return;
  auto read_vec4 = [&](const char *key, std::optional<glm::vec4> &dst) {
    if (const auto it = obj.find(key); it != obj.end()) {
      if (auto v = ParseVec4(*it, tokens))
        dst = *v;
    }
  };
  auto read_vec2 = [&](const char *key, std::optional<glm::vec2> &dst) {
    if (const auto it = obj.find(key); it != obj.end()) {
      if (auto v = ParseVec2(*it, tokens))
        dst = *v;
    }
  };
  auto read_f32 = [&](const char *key, std::optional<f32> &dst) {
    if (const auto it = obj.find(key); it != obj.end()) {
      if (auto v = ParseFloat(*it, tokens))
        dst = *v;
    }
  };
  auto read_str = [&](const char *key, std::optional<std::string> &dst) {
    if (const auto it = obj.find(key); it != obj.end()) {
      if (auto v = ParseString(*it, tokens))
        dst = std::move(*v);
    }
  };

  read_vec4("bg_color", rule.bg_color);
  read_vec4("border_color", rule.border_color);
  read_vec4("text_color", rule.text_color);
  read_vec4("normal_color", rule.normal_color);
  read_vec4("hover_color", rule.hover_color);
  read_vec4("press_color", rule.press_color);
  read_vec4("check_color", rule.check_color);
  read_vec4("track_color", rule.track_color);
  read_vec4("fill_color", rule.fill_color);
  read_vec4("thumb_color", rule.thumb_color);
  read_f32("font_size", rule.font_size);
  read_f32("border", rule.border);
  read_f32("nine_slice", rule.nine_slice);
  read_f32("spacing", rule.spacing);
  read_f32("h_spacing", rule.h_spacing);
  read_f32("v_spacing", rule.v_spacing);
  read_f32("wheel_step_px", rule.wheel_step_px);
  read_vec2("size_px", rule.size_px);
  read_vec4("padding", rule.padding);
  read_str("font_path", rule.font_path);
  read_str("texture_path", rule.texture_path);
}

[[nodiscard]] UIStyleRule ResolveClassRecursive(const std::string &name,
                                                const nlohmann::json &classes,
                                                const nlohmann::json *tokens,
                                                std::unordered_set<std::string> &visiting,
                                                u32 depth) {
  UIStyleRule rule{};
  if (depth >= kMaxExtendsDepth || visiting.contains(name))
    return rule;
  const auto it = classes.find(name);
  if (it == classes.end() || !it->is_object())
    return rule;
  visiting.insert(name);
  if (const auto ext = it->find("extends"); ext != it->end() && ext->is_string()) {
    rule = ResolveClassRecursive(ext->get_ref<const std::string &>(), classes, tokens, visiting,
                                 depth + 1u);
  }
  ApplyJsonRule(*it, tokens, rule);
  visiting.erase(name);
  return rule;
}

[[nodiscard]] bool IsZeroVec4(glm::vec4 v) noexcept {
  return v.x == 0.0f && v.y == 0.0f && v.z == 0.0f && v.w == 0.0f;
}

[[nodiscard]] bool IsZeroVec2(glm::vec2 v) noexcept { return v.x == 0.0f && v.y == 0.0f; }

bool AssignVec4(glm::vec4 &dst, const std::optional<glm::vec4> &src, bool overwrite) noexcept {
  if (!src || (!overwrite && !IsZeroVec4(dst)))
    return false;
  dst = *src;
  return true;
}

bool AssignVec2(glm::vec2 &dst, const std::optional<glm::vec2> &src, bool overwrite) noexcept {
  if (!src || (!overwrite && !IsZeroVec2(dst)))
    return false;
  dst = *src;
  return true;
}

bool AssignFloat(f32 &dst, const std::optional<f32> &src, bool overwrite) noexcept {
  if (!src || (!overwrite && dst != 0.0f))
    return false;
  dst = *src;
  return true;
}

bool AssignAssetRef(assets::AssetRef &dst, const std::optional<std::string> &src, bool overwrite) {
  if (!src || (!overwrite && !dst.path.empty()))
    return false;
  dst.path = *src;
  return true;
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
    for (auto cit = it->begin(); cit != it->end(); ++cit) {
      if (!cit.value().is_object())
        continue;
      std::unordered_set<std::string> visiting;
      resolved.emplace(cit.key(), ResolveClassRecursive(cit.key(), *it, tokens, visiting, 0u));
    }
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
  if (base.is_discarded() || !base.is_object())
    base = nlohmann::json::object();

  nlohmann::json patch = detail::ParseBoundedJson(patch_json_text);
  if (patch.is_discarded()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "UIStyleSheet: invalid RFC 7396 merge patch JSON"});
  }
  MergePatchInPlace(base, patch);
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
  auto mark = [&](ecs::Entity e) {
    touched.insert((static_cast<u64>(e.version) << 32) | static_cast<u64>(e.index));
  };

  auto lookup = [&](const std::string &cls) -> const UIStyleRule * {
    if (cls.empty())
      return nullptr;
    const auto it = resolved_classes_.find(cls);
    return (it != resolved_classes_.end()) ? &it->second : nullptr;
  };

  for (auto [e, p] : world.View<ecs::PanelComponent>()) {
    const UIStyleRule *r = lookup(p.style_class);
    if (!r)
      continue;
    bool ch = false;
    ch |= AssignVec4(p.bg_color, r->bg_color, overwrite_explicit);
    ch |= AssignVec4(p.border_color, r->border_color, overwrite_explicit);
    ch |= AssignFloat(p.border, r->border, overwrite_explicit);
    ch |= AssignFloat(p.nine_slice, r->nine_slice, overwrite_explicit);
    ch |= AssignVec2(p.size_px, r->size_px, overwrite_explicit);
    ch |= AssignAssetRef(p.texture_path, r->texture_path, overwrite_explicit);
    if (ch)
      mark(e);
  }

  for (auto [e, rect] : world.View<ecs::UIRectComponent>()) {
    const UIStyleRule *r = lookup(rect.style_class);
    if (!r)
      continue;
    bool ch = false;
    ch |= AssignVec4(rect.color, r->bg_color, overwrite_explicit);
    ch |= AssignVec2(rect.size_px, r->size_px, overwrite_explicit);
    ch |= AssignAssetRef(rect.texture_path, r->texture_path, overwrite_explicit);
    if (ch)
      mark(e);
  }

  for (auto [e, t] : world.View<ecs::TextComponent>()) {
    const UIStyleRule *r = lookup(t.style_class);
    if (!r)
      continue;
    bool ch = false;
    ch |= AssignVec4(t.color, r->text_color, overwrite_explicit);
    ch |= AssignFloat(t.font_size, r->font_size, overwrite_explicit);
    ch |= AssignAssetRef(t.font_path, r->font_path, overwrite_explicit);
    if (ch)
      mark(e);
  }

  for (auto [e, btn] : world.View<ecs::ButtonComponent>()) {
    const UIStyleRule *r = lookup(btn.style_class);
    if (!r)
      continue;
    bool ch = false;
    ch |= AssignVec4(btn.normal_color, r->normal_color, overwrite_explicit);
    ch |= AssignVec4(btn.hover_color, r->hover_color, overwrite_explicit);
    ch |= AssignVec4(btn.press_color, r->press_color, overwrite_explicit);
    ch |= AssignFloat(btn.font_size, r->font_size, overwrite_explicit);
    ch |= AssignVec2(btn.size_px, r->size_px, overwrite_explicit);
    ch |= AssignAssetRef(btn.font_path, r->font_path, overwrite_explicit);
    if (ch)
      mark(e);
  }

  for (auto [e, cb] : world.View<ecs::UICheckboxComponent>()) {
    const UIStyleRule *r = lookup(cb.style_class);
    if (!r)
      continue;
    bool ch = false;
    ch |= AssignVec4(cb.box_color, r->bg_color, overwrite_explicit);
    ch |= AssignVec4(cb.check_color, r->check_color, overwrite_explicit);
    ch |= AssignVec2(cb.size_px, r->size_px, overwrite_explicit);
    if (ch)
      mark(e);
  }

  for (auto [e, sl] : world.View<ecs::UISliderComponent>()) {
    const UIStyleRule *r = lookup(sl.style_class);
    if (!r)
      continue;
    bool ch = false;
    ch |= AssignVec4(sl.track_color, r->track_color, overwrite_explicit);
    ch |= AssignVec4(sl.fill_color, r->fill_color, overwrite_explicit);
    ch |= AssignVec4(sl.thumb_color, r->thumb_color, overwrite_explicit);
    ch |= AssignVec2(sl.size_px, r->size_px, overwrite_explicit);
    if (ch)
      mark(e);
  }

  for (auto [e, ti] : world.View<ecs::UITextInputComponent>()) {
    const UIStyleRule *r = lookup(ti.style_class);
    if (!r)
      continue;
    bool ch = false;
    ch |= AssignVec4(ti.bg_color, r->bg_color, overwrite_explicit);
    ch |= AssignVec4(ti.text_color, r->text_color, overwrite_explicit);
    ch |= AssignFloat(ti.font_size, r->font_size, overwrite_explicit);
    ch |= AssignVec2(ti.size_px, r->size_px, overwrite_explicit);
    ch |= AssignAssetRef(ti.font_path, r->font_path, overwrite_explicit);
    if (ch)
      mark(e);
  }

  for (auto [e, vb] : world.View<ecs::UIVerticalBoxComponent>()) {
    const UIStyleRule *r = lookup(vb.style_class);
    if (r && AssignFloat(vb.spacing, r->spacing, overwrite_explicit))
      mark(e);
  }

  for (auto [e, hb] : world.View<ecs::UIHorizontalBoxComponent>()) {
    const UIStyleRule *r = lookup(hb.style_class);
    if (r && AssignFloat(hb.spacing, r->spacing, overwrite_explicit))
      mark(e);
  }

  for (auto [e, gb] : world.View<ecs::UIGridBoxComponent>()) {
    const UIStyleRule *r = lookup(gb.style_class);
    if (!r)
      continue;
    bool ch = false;
    ch |= AssignFloat(gb.h_spacing, r->h_spacing, overwrite_explicit);
    ch |= AssignFloat(gb.v_spacing, r->v_spacing, overwrite_explicit);
    if (ch)
      mark(e);
  }

  for (auto [e, sb] : world.View<ecs::UIScrollBoxComponent>()) {
    const UIStyleRule *r = lookup(sb.style_class);
    if (r && AssignFloat(sb.wheel_step_px, r->wheel_step_px, overwrite_explicit))
      mark(e);
  }

  return static_cast<u32>(touched.size());
}

void UIStyleSheet::Clear() noexcept {
  raw_json_ = "{}";
  resolved_classes_.clear();
}

} /* namespace mosaic::ui */
