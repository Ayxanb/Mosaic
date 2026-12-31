#include "modules/editor_theme/ui_motion.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <unordered_map>

#include <imgui_internal.h>

#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/text.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kMaxStepDt = 0.05f;
constexpr f32 kEndless = 1000.0f; // seconds
constexpr f32 kSnapEpsilon = 0.0005f;
constexpr int kStaleFrames = 180;
constexpr int kPruneInterval = 120;

struct AnimEntry {
  f32 value = 0.0f;
  int last_frame = 0;
};

struct AnimStore {
  ImGuiContext *context = nullptr;
  bool reduced = false;
  int last_prune_frame = 0;
  std::unordered_map<ImGuiID, AnimEntry> entries{};
};

AnimStore &Store() noexcept {
  static AnimStore store;
  ImGuiContext *const current = ImGui::GetCurrentContext();
  if (store.context != current) {
    store.entries.clear();
    store.context = current;
    store.last_prune_frame = 0;
    store.reduced = false;
    if (current != nullptr) {
      // The next context may get the address of this one.
      ImGuiContextHook hook;
      hook.Type = ImGuiContextHookType_Shutdown;
      hook.Callback = [](ImGuiContext *, ImGuiContextHook *) { store.context = nullptr; };
      ImGui::AddContextHook(current, &hook);
    }
  }
  return store;
}

} // namespace

void SetReducedMotion(bool reduced) noexcept {
  if (ImGui::GetCurrentContext() != nullptr) {
    Store().reduced = reduced;
  }
}

bool ReducedMotion() noexcept { return ImGui::GetCurrentContext() != nullptr && Store().reduced; }

f32 MotionDelta() noexcept {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 1.0f / 60.0f;
  }
  return Store().reduced ? kEndless : std::clamp(ImGui::GetIO().DeltaTime, 0.0f, kMaxStepDt);
}

f32 Damp(f32 current, f32 target, f32 speed, f32 dt) noexcept {
  if (std::abs(target - current) <= kSnapEpsilon) {
    return target;
  }
  const f32 factor = 1.0f - std::exp(-speed * std::max(dt, 0.0f));
  const f32 next = current + (target - current) * factor;
  return std::abs(target - next) <= kSnapEpsilon ? target : next;
}

f32 EaseOutCubic(f32 t) noexcept {
  const f32 c = std::clamp(t, 0.0f, 1.0f);
  const f32 inv = 1.0f - c;
  return 1.0f - inv * inv * inv;
}

f32 AnimFloat(ImGuiID id, f32 target, f32 speed, f32 initial) noexcept {
  if (ImGui::GetCurrentContext() == nullptr) {
    return target;
  }
  AnimStore &store = Store();
  const int frame = ImGui::GetFrameCount();

  if (frame - store.last_prune_frame >= kPruneInterval) {
    store.last_prune_frame = frame;
    for (auto it = store.entries.begin(); it != store.entries.end();) {
      if (frame - it->second.last_frame > kStaleFrames) {
        it = store.entries.erase(it);
      } else {
        ++it;
      }
    }
  }

  auto it = store.entries.find(id);
  if (it == store.entries.end()) {
    const f32 start = initial >= 0.0f ? initial : target;
    auto [inserted, _] = store.entries.emplace(id, AnimEntry{start, frame});
    if (initial >= 0.0f) {
      inserted->second.value = Damp(start, target, speed, MotionDelta());
    }
    return inserted->second.value;
  }

  if (initial >= 0.0f && frame - it->second.last_frame > 1) {
    it->second.value = initial; // it was away and enters again
  }
  if (it->second.last_frame != frame) {
    it->second.value = Damp(it->second.value, target, speed, MotionDelta());
    it->second.last_frame = frame;
  }
  return it->second.value;
}

// The constants keep the three animations of one item apart.
f32 HoverFade(ImGuiID id, bool hovered) noexcept {
  return AnimFloat(id ^ 0x9e3779b9u, hovered ? 1.0f : 0.0f, kHoverSpeed);
}

f32 PressFade(ImGuiID id, bool pressed) noexcept {
  return AnimFloat(id ^ 0x85ebca6bu, pressed ? 1.0f : 0.0f, kPressSpeed);
}

f32 SelectFade(ImGuiID id, bool selected) noexcept {
  return AnimFloat(id ^ 0xc2b2ae35u, selected ? 1.0f : 0.0f, kSelectSpeed);
}

f32 Presence(ImGuiID id, bool shown) noexcept {
  const f32 t = AnimFloat(id, shown ? 1.0f : 0.0f, shown ? kOverlaySpeed : kLeaveSpeed, 0.0f);
  return !shown && t < 0.02f ? 0.0f : EaseOutCubic(t);
}

ImVec4 LerpColor(const ImVec4 &a, const ImVec4 &b, f32 t) noexcept {
  const f32 c = std::clamp(t, 0.0f, 1.0f);
  return {
      a.x + (b.x - a.x) * c,
      a.y + (b.y - a.y) * c,
      a.z + (b.z - a.z) * c,
      a.w + (b.w - a.w) * c,
  };
}

ImVec4 LerpColor(const glm::vec4 &a, const glm::vec4 &b, f32 t) noexcept {
  return LerpColor(ToImVec4(a), ToImVec4(b), t);
}

ImVec4 VeilColor(const ThemeTokens &tokens, f32 alpha) noexcept {
  const f32 v = tokens.polarity == ThemePolarity::Dark ? 1.0f : 0.0f;
  return {v, v, v, std::clamp(alpha, 0.0f, 1.0f)};
}

ImVec4 WithAlpha(const glm::vec4 &color, f32 alpha) noexcept {
  return {color.r, color.g, color.b, std::clamp(alpha, 0.0f, 1.0f)};
}

ImU32 WithAlphaU32(const glm::vec4 &color, f32 alpha) noexcept {
  return ImGui::ColorConvertFloat4ToU32(WithAlpha(color, alpha));
}

ImU32 MultiplyAlpha(ImU32 color, f32 alpha_mul) noexcept {
  ImVec4 v = ImGui::ColorConvertU32ToFloat4(color);
  v.w = std::clamp(v.w * alpha_mul, 0.0f, 1.0f);
  return ImGui::ColorConvertFloat4ToU32(v);
}

f32 DrawKeycapBadge(ImDrawList &draw_list, ImVec2 right_center, std::string_view text,
                    const ThemeTokens &tokens, f32 scale, f32 alpha) {
  if (text.empty() || alpha <= 0.01f) {
    return 0.0f;
  }
  const f32 font_size = ImGui::GetFontSize() * kSmallText;
  const ImVec2 text_size = ImGui::GetFont()->CalcTextSizeA(font_size, FLT_MAX, 0.0f, text.data(),
                                                           text.data() + text.size());
  const f32 pad_x = 6.0f * scale;
  const f32 pad_y = 2.0f * scale;
  const f32 width = text_size.x + pad_x * 2.0f;
  const f32 height = text_size.y + pad_y * 2.0f;
  const ImVec2 min(right_center.x - width, right_center.y - height * 0.5f);
  const ImVec2 max(right_center.x, right_center.y + height * 0.5f);
  const f32 rounding = std::max(3.0f * scale, tokens.geometry.control_rounding_px * scale * 0.72f);

  const bool dark = tokens.polarity == ThemePolarity::Dark;
  const ImU32 fill =
      ImGui::ColorConvertFloat4ToU32(VeilColor(tokens, (dark ? 0.07f : 0.06f) * alpha));
  const ImU32 border =
      ImGui::ColorConvertFloat4ToU32(VeilColor(tokens, (dark ? 0.14f : 0.14f) * alpha));
  const ImU32 label_col =
      WithAlphaU32(tokens.colors.text_muted, tokens.colors.text_muted.a * alpha);

  draw_list.AddRectFilled(min, max, fill, rounding);
  draw_list.AddRect(min, max, border, rounding);
  const ImVec2 text_pos(min.x + pad_x, min.y + (height - text_size.y) * 0.5f);
  draw_list.AddText(ImGui::GetFont(), font_size, text_pos, label_col, text.data(),
                    text.data() + text.size());
  return width;
}

void DrawSelectionAccentBar(ImDrawList &draw_list, ImVec2 row_min, ImVec2 row_max,
                            const ThemeTokens &tokens, f32 t, f32 scale) {
  if (t <= 0.01f) {
    return;
  }
  const f32 eased = EaseOutCubic(t);
  const f32 bar_w = std::max(2.5f * scale, 2.0f);
  const f32 full_h = (row_max.y - row_min.y) - 6.0f * scale;
  if (full_h <= 2.0f) {
    return;
  }
  const f32 half_h = full_h * 0.5f * eased;
  const f32 cy = (row_min.y + row_max.y) * 0.5f;
  const ImVec2 bar_min(row_min.x + 1.0f * scale, cy - half_h);
  const ImVec2 bar_max(row_min.x + 1.0f * scale + bar_w, cy + half_h);
  const ImU32 col = WithAlphaU32(tokens.colors.accent, tokens.colors.accent.a * eased);
  draw_list.AddRectFilled(bar_min, bar_max, col, bar_w * 0.5f);
}

void DrawTreeIndentGuides(ImDrawList &draw_list, f32 base_x, f32 indent_step, u32 depth,
                          f32 row_top, f32 row_bottom, const ThemeTokens &tokens) {
  if (depth == 0u || indent_step <= 1.0f) {
    return;
  }
  const bool dark = tokens.polarity == ThemePolarity::Dark;
  const ImU32 line_col = ImGui::ColorConvertFloat4ToU32(VeilColor(tokens, dark ? 0.075f : 0.09f));
  for (u32 level = 0u; level < depth; ++level) {
    const f32 x =
        std::floor(base_x + static_cast<f32>(level) * indent_step + indent_step * 0.5f) + 0.5f;
    draw_list.AddLine(ImVec2(x, row_top), ImVec2(x, row_bottom), line_col, 1.0f);
  }
}

} // namespace mosaic::editor
