#include "modules/editor_inspector/inspector_panel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numbers>
#include <string_view>

#include <IconsLucide.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <glm/gtc/color_space.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/logging.hpp>

#include "host/ui_frame.hpp"
#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/asset_preview.hpp"
#include "modules/editor_core/fuzzy_match.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/search_field.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

MOSAIC_LOG_CATEGORY(LogInspector, "Inspector", ::mosaic::logging::Priority::Info);

constexpr f64 kDegrees = 180.0 / std::numbers::pi;
constexpr const char *kDegreeSign = "\xC2\xB0";
// Lengths at a UI scale of 1.
constexpr f32 kIndent = 10.0f;
constexpr f32 kColumnGap = 8.0f;
constexpr f32 kSmallestLabel = 64.0f;
constexpr f32 kLargestLabelShare = 0.42f;
constexpr f32 kTitleScale = 0.9f; // of the base font size

[[nodiscard]] f32 Px(f32 at_scale_one) {
  return std::round(at_scale_one * ImGui::GetStyle().FontScaleMain);
}

[[nodiscard]] u64 RowKey(std::string_view component, std::string_view id) {
  return base::HashCombine64(base::Fnv1a64(component), base::Fnv1a64(id));
}

void Text(ImDrawList &draw_list, ImVec2 min, ImVec2 max, ImU32 color, std::string_view text) {
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::RenderTextEllipsis(&draw_list, min, max, max.x, text.data(), text.data() + text.size(),
                            nullptr);
  ImGui::PopStyleColor();
}

// A frame with the text in it, which acts as a button.
bool Pill(const char *id, std::string_view text, ImVec2 size, bool muted) {
  const bool pressed = ImGui::InvisibleButton(id, size);
  const ImGuiID item_id = ImGui::GetItemID();
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  const f32 hover_t =
      AnimFloat(item_id ^ 0x9e3779b9u, ImGui::IsItemHovered() ? 1.0f : 0.0f, kHoverSpeed);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const ImVec4 bg = LerpColor(ImGui::GetStyleColorVec4(ImGuiCol_FrameBg),
                              ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered), hover_t);
  const f32 rounding = size.y * 0.5f;
  draw_list.AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(bg), rounding);
  draw_list.AddRect(min, max, ImGui::GetColorU32(ImGuiCol_Border), rounding);
  const f32 padding = std::min(Px(10.0f), size.x * 0.2f);
  const f32 y = std::floor(min.y + (size.y - ImGui::GetFontSize()) * 0.5f);
  Text(draw_list, ImVec2(min.x + padding, y), ImVec2(max.x - padding, max.y),
       ImGui::GetColorU32(muted ? ImGuiCol_TextDisabled : ImGuiCol_Text), text);
  return pressed;
}

// A square button of the height of a frame, without a background.
[[nodiscard]] bool RowButton(const char *id, const char *icon, const char *tooltip,
                             bool enabled = true) {
  const f32 side = ImGui::GetFrameHeight();
  ImGui::BeginDisabled(!enabled);
  ImGui::PushID(id);
  const bool pressed = ImGui::InvisibleButton("##row_btn", ImVec2(side, side));
  const ImGuiID btn_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  const bool held = ImGui::IsItemActive();
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  ImGui::PopID();
  ImGui::EndDisabled();

  const f32 hover_t =
      AnimFloat(btn_id ^ 0x9e3779b9u, (enabled && hovered) ? 1.0f : 0.0f, kHoverSpeed);
  const f32 press_t =
      AnimFloat(btn_id ^ 0x85ebca6bu, (enabled && hovered && held) ? 1.0f : 0.0f, kPressSpeed);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  if (hover_t > 0.01f) {
    const ImVec4 fill = LerpColor(ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered),
                                  ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive), press_t);
    draw_list.AddRectFilled(min, max, MultiplyAlpha(ImGui::ColorConvertFloat4ToU32(fill), hover_t),
                            ImGui::GetStyle().FrameRounding);
  }
  const ImVec2 glyph_sz = ImGui::CalcTextSize(icon);
  const ImVec2 pos(std::floor((min.x + max.x - glyph_sz.x) * 0.5f),
                   std::floor((min.y + max.y - glyph_sz.y) * 0.5f));
  draw_list.AddText(pos, ImGui::GetColorU32(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled), icon);
  ImGui::SetItemTooltip("%s", tooltip);
  return pressed;
}

// "%.3f kg": the unit is no part of the conversion.
void Format(char (&out)[48], const char *conversion, std::string_view unit) {
  int at = std::snprintf(out, sizeof(out), "%s%s", conversion, unit.empty() ? "" : " ");
  for (const char c : unit) {
    if (at + 3 >= static_cast<int>(sizeof(out)))
      break;
    out[at++] = c;
    if (c == '%')
      out[at++] = '%';
  }
  out[at] = '\0';
}

// The most decimals with which the number fits.
void Fit(char (&out)[32], f64 value, f32 width) {
  for (int decimals = 3; decimals >= 0; --decimals) {
    std::snprintf(out, sizeof(out), "%.*f", decimals, value);
    if (ImGui::CalcTextSize(out).x <= width)
      return;
  }
}

[[nodiscard]] JsonValue IntegerJson(f64 value) {
  return value < 0.0 ? JsonValue(static_cast<i64>(value)) : JsonValue(static_cast<u64>(value));
}

[[nodiscard]] std::string_view FileName(std::string_view path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string_view::npos ? path : path.substr(slash + 1u);
}

} // namespace

void InspectorPanel::Report(const VoidResult &result) {
  if (result) {
    error_.clear();
    return;
  }
  error_ = result.error().message;
  LOG_WARN(LogInspector, "{}", error_);
}

void InspectorPanel::SealWhenReleased() {
  if (ImGui::IsItemDeactivated())
    model_.Seal();
}

void InspectorPanel::DrawHeader() {
  const std::span<const EditId> ids = model_.Ids();
  const ecs::World &world = ctx_.document.World();
  if (ids.size() > 1u) {
    ImGui::AlignTextToFramePadding();
    ImGui::Text(ICON_LC_BOXES "  %zu entities", ids.size());
    return;
  }
  const ecs::Entity entity = ctx_.directory.Resolve(ids.back());
  if (!world.IsValid(entity))
    return;
  ImGui::PushID(static_cast<int>(entity.index));
  const ImGuiID field = ImGui::GetID("##name");
  if (ImGui::GetActiveID() != field) {
    const auto *name = world.TryGetConst<ecs::NameComponent>(entity);
    name_ = {};
    if (name != nullptr) {
      const std::string_view text = name->Get();
      std::memcpy(name_.data(), text.data(), std::min(text.size(), name_.size() - 1u));
    }
  }
  char hint[32];
  std::snprintf(hint, sizeof(hint), "Entity %u", entity.index);
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputTextWithHint("##name", hint, name_.data(), name_.size());
  if (ImGui::IsItemDeactivatedAfterEdit())
    Report(model_.Rename(name_.data()));
  ImGui::PopID();
}

void InspectorPanel::DrawNumber(const Section &section, const FieldRow &row, f32 width) {
  const bool integer = row.kind == ControlKind::Integer;
  const f64 scale = row.angle ? kDegrees : 1.0;
  const auto stored = row.value.View().AsF64();
  f64 value = (stored ? *stored : 0.0) * scale;
  const f64 min = row.min * scale;
  const f64 max = row.max * scale;
  char format[48];
  if (row.mixed)
    std::snprintf(format, sizeof(format), "Mixed");
  else if (row.angle)
    Format(format, "%.1f", kDegreeSign);
  else
    Format(format, integer ? "%.0f" : "%.3f", row.unit);
  ImGui::SetNextItemWidth(width);
  bool changed = false;
  if (row.slider) {
    // The number is under the grab for some values, so the grab is see-through.
    ImVec4 grab = ImGui::GetStyleColorVec4(ImGuiCol_SliderGrab);
    grab.w *= 0.35f;
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, grab);
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, grab);
    changed = ImGui::SliderScalar("##value", ImGuiDataType_Double, &value, &min, &max, format,
                                  ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopStyleColor(2);
  } else {
    const f64 speed = row.step > 0.0 ? row.step * scale
                      : integer      ? 0.2
                      : row.angle    ? 0.5
                                     : std::max(0.01, std::abs(value) * 0.005);
    changed =
        ImGui::DragScalar("##value", ImGuiDataType_Double, &value, static_cast<f32>(speed),
                          std::isfinite(min) ? &min : nullptr, std::isfinite(max) ? &max : nullptr,
                          format, ImGuiSliderFlags_AlwaysClamp);
  }
  if (changed) {
    const f64 written = value / scale;
    Report(model_.Set(section.component, row.path,
                      integer ? IntegerJson(std::round(written)) : JsonValue(written)));
  }
  SealWhenReleased();
}

// The numbers of a vector, or the degrees of a rotation, side by side with their axes.
void InspectorPanel::DrawVector(const Section &section, const FieldRow &row, f32 width) {
  const bool rotation = row.kind == ControlKind::Rotation;
  const u32 count = rotation ? 3u : static_cast<u32>(row.value.Size());
  const f64 scale = row.angle ? kDegrees : 1.0;
  std::array<f64, 4> numbers{};
  for (u64 i = 0u; i < std::min<u64>(row.value.Size(), 4u); ++i) {
    const auto number = row.value.At(i).AsF64();
    numbers[i] = number ? *number : 0.0;
  }
  EulerAngles *angles = nullptr;
  if (rotation) {
    angles = &rotations_[RowKey(section.component, row.id)];
    const glm::vec3 degrees =
        angles->Sync(glm::quat(static_cast<f32>(numbers[0]), static_cast<f32>(numbers[1]),
                               static_cast<f32>(numbers[2]), static_cast<f32>(numbers[3])));
    numbers = {degrees.x, degrees.y, degrees.z, 0.0};
  }
  const std::array<ImU32, 4> colors = {
      ToImU32(theme_->colors.danger), ToImU32(theme_->colors.success),
      ToImU32(theme_->colors.accent), ToImU32(theme_->colors.text_muted)};
  const f32 gap = Px(2.0f);
  const f32 each =
      std::floor((width - gap * static_cast<f32>(count - 1u)) / static_cast<f32>(count));
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  for (u32 i = 0u; i < count; ++i) {
    if (i > 0u)
      ImGui::SameLine(0.0f, gap);
    ImGui::PushID(static_cast<int>(i));
    f64 value = numbers[i] * (rotation ? 1.0 : scale);
    const f64 min = row.min * scale;
    const f64 max = row.max * scale;
    const f64 speed = row.step > 0.0          ? row.step * scale
                      : rotation || row.angle ? 0.5
                                              : std::max(0.01, std::abs(value) * 0.005);
    ImGui::SetNextItemWidth(i + 1u < count ? each : width - static_cast<f32>(i) * (each + gap));
    const ImGuiID id = ImGui::GetID("##axis");
    // The format holds no conversion: the text is drawn here, and typing uses the default.
    const bool changed = ImGui::DragScalar(
        "##axis", ImGuiDataType_Double, &value, static_cast<f32>(speed),
        !rotation && std::isfinite(min) ? &min : nullptr,
        !rotation && std::isfinite(max) ? &max : nullptr, " ", ImGuiSliderFlags_AlwaysClamp);
    if (changed) {
      if (rotation) {
        if (model_.Ids().size() > 1u) {
          Report(model_.SetRotationAxis(section.component, row.path, static_cast<int>(i),
                                        static_cast<f32>(value)));
        } else {
          glm::vec3 degrees(static_cast<f32>(numbers[0]), static_cast<f32>(numbers[1]),
                            static_cast<f32>(numbers[2]));
          degrees[static_cast<int>(i)] = static_cast<f32>(value);
          const glm::quat turned = angles->Set(degrees);
          JsonValue quat = JsonValue::Array();
          for (const f32 part : {turned.w, turned.x, turned.y, turned.z})
            (void)quat.Push(JsonValue(part));
          Report(model_.Set(section.component, row.path, quat));
        }
      } else {
        FieldPath path = row.path;
        path.push_back({.index = i, .element = true});
        Report(model_.Set(section.component, path, JsonValue(value / scale)));
      }
    }
    SealWhenReleased();
    if (!ImGui::TempInputIsActive(id)) {
      const ImVec2 min_at = ImGui::GetItemRectMin();
      const ImVec2 max_at = ImGui::GetItemRectMax();
      const char axis[2] = {"XYZW"[i], '\0'};
      const f32 y = std::floor(min_at.y + (max_at.y - min_at.y - ImGui::GetFontSize()) * 0.5f);
      draw_list.AddText(ImVec2(min_at.x + Px(4.0f), y), colors[i], axis);
      const f32 left = min_at.x + Px(4.0f) + ImGui::CalcTextSize(axis).x + Px(2.0f);
      const f32 room = max_at.x - left - Px(3.0f);
      const bool differs = rotation ? row.mixed : (row.mixed_parts & (1u << i)) != 0u;
      char text[32] = "--";
      if (!differs)
        Fit(text, value, room);
      const f32 text_width = ImGui::CalcTextSize(text).x;
      draw_list.PushClipRect(ImVec2(left, min_at.y), ImVec2(max_at.x - Px(2.0f), max_at.y), true);
      draw_list.AddText(ImVec2(std::floor(left + std::max(0.0f, (room - text_width) * 0.5f)), y),
                        ImGui::GetColorU32(differs ? ImGuiCol_TextDisabled : ImGuiCol_Text), text);
      draw_list.PopClipRect();
    }
    ImGui::PopID();
  }
}

void InspectorPanel::DrawColor(const Section &section, const FieldRow &row, f32 width) {
  const bool packed = row.kind == ControlKind::PackedColor;
  glm::vec4 shown(0.0f, 0.0f, 0.0f, 1.0f);
  bool alpha = packed;
  if (packed) {
    const auto bits = row.value.View().AsU64();
    const u32 value = bits ? static_cast<u32>(*bits) : 0u;
    for (int i = 0; i < 4; ++i)
      shown[i] = static_cast<f32>((value >> (8 * i)) & 0xFFu) / 255.0f;
  } else {
    alpha = row.value.Size() == 4u;
    for (u64 i = 0u; i < std::min<u64>(row.value.Size(), 4u); ++i) {
      const auto number = row.value.At(i).AsF64();
      shown[static_cast<int>(i)] = number ? static_cast<f32>(*number) : 0.0f;
    }
    // The field is linear; colors on screen are sRGB-encoded.
    shown = glm::vec4(glm::convertLinearToSRGB(glm::vec3(shown)), shown.a);
  }
  const ImVec4 swatch(shown.r, shown.g, shown.b, alpha ? shown.a : 1.0f);
  if (ImGui::ColorButton("##swatch", swatch, ImGuiColorEditFlags_NoTooltip,
                         ImVec2(width, ImGui::GetFrameHeight()))) {
    picked_ = shown;
    ImGui::OpenPopup("##picker");
  }
  if (row.mixed) {
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList &draw_list = *ImGui::GetWindowDrawList();
    draw_list.AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_PopupBg),
                            ImGui::GetStyle().FrameRounding);
    draw_list.AddText(ImVec2(min.x + Px(8.0f), min.y + ImGui::GetStyle().FramePadding.y),
                      ImGui::GetColorU32(ImGuiCol_TextDisabled), "Mixed");
  }
  if (!ImGui::BeginPopup("##picker"))
    return;
  const ImGuiColorEditFlags flags =
      alpha ? ImGuiColorEditFlags_AlphaBar : ImGuiColorEditFlags_NoAlpha;
  if (ImGui::ColorPicker4("##color", &picked_.x, flags)) {
    if (packed) {
      u32 value = 0u;
      for (int i = 0; i < 4; ++i)
        value |= static_cast<u32>(std::lround(std::clamp(picked_[i], 0.0f, 1.0f) * 255.0f))
                 << (8 * i);
      Report(model_.Set(section.component, row.path, JsonValue(static_cast<u64>(value))));
    } else {
      const glm::vec3 linear = glm::convertSRGBToLinear(glm::vec3(picked_));
      JsonValue color = JsonValue::Array();
      for (const f32 part : {linear.r, linear.g, linear.b})
        (void)color.Push(JsonValue(part));
      if (alpha)
        (void)color.Push(JsonValue(picked_.a));
      Report(model_.Set(section.component, row.path, color));
    }
  }
  SealWhenReleased();
  ImGui::EndPopup();
}

void InspectorPanel::DrawEnum(const Section &section, const FieldRow &row, f32 width) {
  const auto current = row.value.View().AsString();
  const std::string_view name = current ? *current : std::string_view();
  const std::string preview = row.mixed ? "Mixed" : EnumeratorLabel(name);
  ImGui::SetNextItemWidth(width);
  const bool open = ImGui::BeginCombo("##value", preview.c_str(), ImGuiComboFlags_NoArrowButton);
  if (!open) {
    const ImVec2 max = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(max.x - ImGui::GetFontSize() - Px(6.0f),
               ImGui::GetItemRectMin().y + ImGui::GetStyle().FramePadding.y),
        ImGui::GetColorU32(ImGuiCol_TextDisabled), ICON_LC_CHEVRON_DOWN);
    return;
  }
  for (const std::string &option : row.enumerators) {
    if (ImGui::Selectable(EnumeratorLabel(option).c_str(), !row.mixed && option == name)) {
      Report(model_.Set(section.component, row.path, JsonValue(std::string_view(option))));
      model_.Seal();
    }
  }
  ImGui::EndCombo();
}

void InspectorPanel::CommitText(const Section &section, const FieldRow &row,
                                std::string_view text) {
  if (row.kind == ControlKind::Asset) {
    // The guid would win over the path, so a typed path comes without one.
    JsonValue asset = JsonValue::Object();
    (void)asset.Set("guid", JsonValue("00000000000000000000000000000000"));
    (void)asset.Set("path", JsonValue(text));
    Report(model_.Set(section.component, row.path, asset));
  } else {
    Report(model_.Set(section.component, row.path, JsonValue(text)));
  }
  model_.Seal();
}

void InspectorPanel::DrawText(const Section &section, const FieldRow &row, f32 width) {
  // ImGui types into the row's buffer, which lives until the value is read again.
  char *buffer = const_cast<char *>(row.text.data());
  ImGui::SetNextItemWidth(width);
  ImGui::InputTextWithHint("##value", row.mixed ? "Mixed" : "", buffer, row.text.size());
  if (ImGui::IsItemDeactivatedAfterEdit())
    CommitText(section, row, row.text.data());
}

// A file of the asset browser over the item drawn last.
void InspectorPanel::DropAsset(const Section &section, const FieldRow &row) {
  if (!ImGui::BeginDragDropTarget())
    return;
  if (const ImGuiPayload *peeked = ImGui::GetDragDropPayload();
      peeked != nullptr && peeked->IsDataType(kAssetPayload)) {
    const std::string_view path = static_cast<const char *>(peeked->Data);
    if (!AcceptsAsset(row, path)) {
      ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                          ToImU32(theme_->colors.danger),
                                          ImGui::GetStyle().FrameRounding);
      ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    } else if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(kAssetPayload)) {
      CommitText(section, row, static_cast<const char *>(payload->Data));
    }
  }
  ImGui::EndDragDropTarget();
}

void InspectorPanel::DrawPathPill(const Section &section, const FieldRow &row, f32 width) {
  const u64 key = RowKey(section.component, row.id);
  const std::string_view path = PathOf(row);
  const f32 button = ImGui::GetFrameHeight();
  const f32 field = std::max(width - button - Px(2.0f), 1.0f);
  if (editing_ == key) {
    if (focus_editing_) {
      ImGui::SetKeyboardFocusHere();
      focus_editing_ = false;
    }
    char *buffer = const_cast<char *>(row.text.data());
    ImGui::SetNextItemWidth(field);
    ImGui::InputText("##path", buffer, row.text.size(), ImGuiInputTextFlags_AutoSelectAll);
    if (ImGui::IsItemDeactivated()) {
      if (ImGui::IsItemDeactivatedAfterEdit() && (row.mixed || path != buffer))
        CommitText(section, row, row.text.data());
      editing_ = 0u;
    }
  } else {
    const std::string_view shown = row.mixed      ? std::string_view("Mixed")
                                   : path.empty() ? std::string_view("None")
                                                  : FileName(path);
    if (Pill("##pill", shown, ImVec2(field, ImGui::GetFrameHeight()), row.mixed || path.empty())) {
      if (ImGui::GetIO().KeyShift && !path.empty()) {
        if (auto *preview = app_->Query<AssetPreview>())
          preview->Show(path);
      } else {
        editing_ = key;
        focus_editing_ = true;
      }
    }
    DropAsset(section, row);
    if (!path.empty() && !row.mixed)
      ImGui::SetItemTooltip("%.*s", static_cast<int>(path.size()), path.data());
  }
  ImGui::SameLine(0.0f, Px(2.0f));
  // A unit shape is no file to look at.
  if (RowButton("preview", ICON_LC_EYE, "Preview",
                !path.empty() && !row.mixed && !path.starts_with("shape:"))) {
    if (auto *preview = app_->Query<AssetPreview>())
      preview->Show(path);
  }
}

void InspectorPanel::DrawEntity(const Section &section, const FieldRow &row, f32 width) {
  const ecs::World &world = ctx_.document.World();
  const f32 button = ImGui::GetFrameHeight();
  const bool alive = world.IsValid(row.target);
  std::string_view name = "None";
  char unnamed[32];
  if (row.mixed) {
    name = "Mixed";
  } else if (alive) {
    const auto *component = world.TryGetConst<ecs::NameComponent>(row.target);
    name = component != nullptr ? component->Get() : std::string_view();
    if (name.empty()) {
      std::snprintf(unnamed, sizeof(unnamed), "Entity %u", row.target.index);
      name = unnamed;
    }
  }
  if (Pill("##entity", name, ImVec2(std::max(width - button - Px(2.0f), 1.0f), button),
           row.mixed || !alive) &&
      alive && !row.mixed)
    ctx_.selection.Set(ctx_.directory.IdOf(row.target));
  ImGui::SameLine(0.0f, Px(2.0f));
  if (RowButton("choose", ICON_LC_CROSSHAIR, "Choose an entity")) {
    choices_.clear();
    for (const ecs::Entity entity : world.Entities()) {
      const auto *component = world.TryGetConst<ecs::NameComponent>(entity);
      std::string label(component != nullptr ? component->Get() : std::string_view());
      if (label.empty())
        label = "Entity " + std::to_string(entity.index);
      choices_.emplace_back(std::move(label), ctx_.directory.IdOf(entity));
    }
    entity_query_ = {};
    choice_order_.resize(choices_.size());
    for (u32 i = 0u; i < choice_order_.size(); ++i)
      choice_order_[i] = i;
    ImGui::OpenPopup("##entities");
  }
  if (!ImGui::BeginPopup("##entities"))
    return;
  if (ImGui::IsWindowAppearing())
    ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(Px(220.0f));
  if (SearchField("##query", "Search", entity_query_)) {
    std::vector<std::string_view> labels;
    labels.reserve(choices_.size());
    for (const auto &[label, id] : choices_)
      labels.push_back(label);
    RankByQuery(entity_query_.data(), labels, choice_order_);
  }
  const auto choose = [&](EditId id) {
    Report(model_.SetEntity(section.component, row.path.front().key, id));
    model_.Seal();
    ImGui::CloseCurrentPopup();
  };
  if (ImGui::BeginChild("##list", ImVec2(Px(220.0f), Px(240.0f)))) {
    if (ImGui::Selectable("None"))
      choose(EditId::None);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(choice_order_.size()));
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const auto &[label, id] = choices_[choice_order_[static_cast<size_t>(i)]];
        ImGui::PushID(i);
        if (ImGui::Selectable(label.c_str()))
          choose(id);
        ImGui::PopID();
      }
    }
  }
  ImGui::EndChild();
  ImGui::EndPopup();
}

void InspectorPanel::DrawList(const Section &section, const FieldRow &row, f32 width) {
  const f32 button = ImGui::GetFrameHeight();
  ImGui::AlignTextToFramePadding();
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const u64 size = row.value.Size();
  if (row.mixed)
    ImGui::TextDisabled("Mixed");
  else
    ImGui::TextDisabled("%llu %s", static_cast<unsigned long long>(size),
                        size == 1u ? "item" : "items");
  ImGui::SameLine();
  ImGui::SetCursorScreenPos(ImVec2(at.x + width - button, at.y));
  if (RowButton("add", ICON_LC_PLUS,
                row.can_add ? "Add an element" : "An element of this list cannot be made up",
                row.can_add))
    Report(model_.Append(section.component, row.path));
}

void InspectorPanel::DrawRow(const Section &section, const FieldRow &row, const Columns &columns) {
  ImGui::PushID(row.id.c_str());
  const f32 height = ImGui::GetFrameHeight();
  const ImVec2 at(columns.left, ImGui::GetCursorScreenPos().y);
  const f32 indent = static_cast<f32>(row.depth) * Px(kIndent);
  ImGui::SetCursorScreenPos(at);
  ImGui::Dummy(ImVec2(columns.label, height));
  const ImVec2 label_min(at.x + indent, at.y + ImGui::GetStyle().FramePadding.y);
  const ImVec2 label_max(at.x + columns.label, at.y + height);
  Text(*ImGui::GetWindowDrawList(), label_min, label_max, ImGui::GetColorU32(ImGuiCol_TextDisabled),
       row.label);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
    if (!row.tooltip.empty())
      ImGui::SetTooltip("%s", row.tooltip.c_str());
    else if (ImGui::CalcTextSize(row.label.c_str()).x > label_max.x - label_min.x)
      ImGui::SetTooltip("%s", row.label.c_str());
  }
  ImGui::SameLine(0.0f, 0.0f);
  ImGui::SetCursorScreenPos(ImVec2(at.x + columns.label + Px(kColumnGap), at.y));

  f32 width = columns.control;
  if (row.element)
    width = std::max(width - height - Px(2.0f), 1.0f);
  const ImVec2 control = ImGui::GetCursorScreenPos();
  switch (row.kind) {
  case ControlKind::Bool: {
    const auto stored = row.value.View().AsBool();
    bool value = stored && *stored;
    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, row.mixed);
    if (ImGui::Checkbox("##value", &value)) {
      Report(model_.Set(section.component, row.path, JsonValue(value)));
      model_.Seal();
    }
    ImGui::PopItemFlag();
    break;
  }
  case ControlKind::Integer:
  case ControlKind::Number:
    DrawNumber(section, row, width);
    break;
  case ControlKind::Vector:
  case ControlKind::Rotation:
    DrawVector(section, row, width);
    break;
  case ControlKind::Color:
  case ControlKind::PackedColor:
    DrawColor(section, row, width);
    break;
  case ControlKind::Enum:
    DrawEnum(section, row, width);
    break;
  case ControlKind::Text:
    DrawText(section, row, width);
    break;
  case ControlKind::Asset:
  case ControlKind::Path:
    DrawPathPill(section, row, width);
    break;
  case ControlKind::Entity:
    DrawEntity(section, row, width);
    break;
  case ControlKind::List:
    DrawList(section, row, width);
    break;
  case ControlKind::Group:
    ImGui::Dummy(ImVec2(width, height));
    break;
  case ControlKind::ReadOnly:
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Not editable");
    break;
  }
  if (row.element) {
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(control.x + columns.control - height, control.y));
    if (RowButton("remove", ICON_LC_X, "Remove the element"))
      Report(model_.Erase(section.component, row.path));
  }
  ImGui::PopID();
}

void InspectorPanel::DrawSection(const Section &section, const Columns &columns) {
  ImGui::PushID(section.component.c_str());
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  ImGui::Dummy(ImVec2(0.0f, Px(4.0f)));
  const f32 height = ImGui::GetFrameHeight();
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const f32 width = ImGui::GetContentRegionAvail().x;
  if (ImGui::InvisibleButton("##title", ImVec2(std::max(width - height, 1.0f), height))) {
    if (!folded_.erase(section.component))
      folded_.insert(section.component);
  }
  const bool folded = folded_.contains(section.component);
  const bool hovered = ImGui::IsItemHovered();
  ImGui::PushFont(nullptr, theme_->typography.base_size_px * kTitleScale);
  const f32 y = std::floor(min.y + (height - ImGui::GetFontSize()) * 0.5f);
  Text(draw_list, ImVec2(min.x, y), ImVec2(min.x + width - height, min.y + height),
       ImGui::GetColorU32(hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled), section.title);
  if (folded) {
    const f32 after = min.x + ImGui::CalcTextSize(section.title.c_str()).x + Px(6.0f);
    draw_list.AddText(ImVec2(after, y), ImGui::GetColorU32(ImGuiCol_TextDisabled),
                      ICON_LC_CHEVRON_RIGHT);
  }
  ImGui::PopFont();
  ImGui::SameLine(0.0f, 0.0f);
  if (RowButton("menu", ICON_LC_ELLIPSIS, "Component actions"))
    ImGui::OpenPopup("##actions");
  if (ImGui::BeginPopup("##actions")) {
    if (ImGui::MenuItem(ICON_LC_ROTATE_CCW "  Reset", nullptr, false, section.has_json))
      Report(model_.Reset(section.component));
    if (ImGui::MenuItem(ICON_LC_TRASH_2 "  Remove"))
      Report(model_.Remove(section.component));
    ImGui::EndPopup();
  }
  const f32 line = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y * 0.5f;
  draw_list.AddLine(ImVec2(min.x, line), ImVec2(min.x + width, line),
                    ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);
  if (!folded) {
    if (!section.has_json) {
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
      ImGui::TextWrapped("This component has no JSON form and cannot be edited here.");
      ImGui::PopStyleColor();
    }
    for (const FieldRow &row : section.rows)
      DrawRow(section, row, columns);
  }
  ImGui::PopID();
}

void InspectorPanel::DrawAddComponent() {
  ImGui::Dummy(ImVec2(0.0f, Px(8.0f)));
  const bool pressed = ImGui::Button(ICON_LC_PLUS "  Add component", ImVec2(-1.0f, 0.0f));
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  // A request scrolls the button into view first and opens the list where it then is.
  bool requested = false;
  if (std::exchange(add_scrolled_, false))
    requested = true;
  else if (std::exchange(add_requested_, false)) {
    ImGui::SetScrollHereY(1.0f);
    add_scrolled_ = true;
  }
  if (pressed || requested) {
    add_query_ = {};
    ImGui::OpenPopup("##add");
  }
  const f32 width = std::max(max.x - min.x, Px(220.0f));
  // Below the button, or above it near the bottom of the window.
  const bool below = ImGui::GetMainViewport()->Size.y - max.y > Px(320.0f);
  ImGui::SetNextWindowPos(ImVec2(max.x, below ? max.y + Px(2.0f) : min.y - Px(2.0f)),
                          ImGuiCond_Appearing, ImVec2(1.0f, below ? 0.0f : 1.0f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, Px(320.0f)));
  if (!ImGui::BeginPopup("##add"))
    return;
  if (ImGui::IsWindowAppearing())
    ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(-1.0f);
  SearchField("##query", "Search components", add_query_);
  // Listed in every frame: reloading game code frees the descriptions of its components.
  const std::vector<const serialize::ComponentTypeDesc *> addable =
      model_.Addable(add_query_.data());
  const serialize::ComponentTypeDesc *chosen = nullptr;
  if (!addable.empty() && ImGui::IsKeyPressed(ImGuiKey_Enter, false))
    chosen = addable.front();
  std::string_view group;
  for (const serialize::ComponentTypeDesc *type : addable) {
    if (group.data() == nullptr || type->group != group) {
      group = type->group;
      ImGui::TextDisabled("%s", type->group.c_str());
    }
    ImGui::PushID(type->stable_name.c_str());
    if (ImGui::Selectable(type->display_name.c_str()))
      chosen = type;
    ImGui::PopID();
  }
  if (addable.empty())
    ImGui::TextDisabled("No components");
  if (chosen != nullptr) {
    Report(model_.Add(chosen->stable_name));
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void InspectorPanel::Draw(UiFrame &ui) {
  app_ = &ui.GetApp();
  theme_ = &app_->Query<ThemeService>()->Current();
  if (model_.Ids().empty()) {
    add_requested_ = false;
    model_.Refresh();
  }
  if (model_.Ids().empty()) {
    const char *line = "Select an entity to inspect it";
    const f32 room = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::max(0.0f, (room - ImGui::CalcTextSize(line).x) * 0.5f));
    ImGui::TextDisabled("%s", line);
    return;
  }

  ImGui::PushID(static_cast<int>(model_.Ids().back()));
  DrawHeader();
  if (!error_.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(theme_->colors.danger));
    ImGui::TextWrapped("%s", error_.c_str());
    ImGui::PopStyleColor();
  }

  // One label column for all sections, as wide as the longest label asks for.
  const f32 room = ImGui::GetContentRegionAvail().x;
  f32 widest = 0.0f;
  for (const Section &section : model_.Sections()) {
    for (const FieldRow &row : section.rows)
      widest = std::max(widest, ImGui::CalcTextSize(row.label.c_str()).x +
                                    static_cast<f32>(row.depth) * Px(kIndent));
  }
  const f32 label =
      std::floor(std::max(Px(kSmallestLabel), std::min(widest, room * kLargestLabelShare)));
  const Columns columns{.left = ImGui::GetCursorScreenPos().x,
                        .label = label,
                        .control = std::max(room - label - Px(kColumnGap), 1.0f)};
  for (const Section &section : model_.Sections())
    DrawSection(section, columns);
  DrawAddComponent();
  ImGui::PopID();

  // Read again after drawing: a text field that loses the keyboard to a click elsewhere still
  // writes to the entity it was typed for.
  model_.Refresh();
  if (seen_selection_ != ctx_.selection.Revision()) {
    seen_selection_ = ctx_.selection.Revision();
    model_.Seal();
    rotations_.clear();
    editing_ = 0u;
    error_.clear();
  }
}

} // namespace mosaic::editor
