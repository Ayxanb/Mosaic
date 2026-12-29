#include "modules/editor_theme_studio/theme_studio.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <utility>

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "modules/editor_core/file_dialogs.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_choice.hpp"

namespace mosaic::editor {

namespace {

// Lengths at a UI scale of 1.
constexpr f32 kWidth = 320.0f;
constexpr f32 kPadding = 14.0f;
constexpr f32 kFieldHeight = 132.0f;
constexpr f32 kDotRadius = 8.0f;
constexpr f32 kLabelPart = 0.46f;
constexpr f32 kNumberWidth = 46.0f;

} // namespace

ThemeStudio::ThemeStudio(const Services &services, ThemeLibrary library,
                         std::string state_directory)
    : services_(services), library_(std::move(library)),
      state_directory_(std::move(state_directory)) {}

const ThemeTokens &ThemeStudio::Tokens() const noexcept {
  return draft_ ? *draft_ : services_.theme.Loaded();
}

void ThemeStudio::Report(const char *title, const VoidResult &result) const {
  auto *notices = services_.app.Query<Notifications>();
  if (notices == nullptr) {
    return;
  }
  if (result) {
    notices->Dismiss(kDocument);
  } else {
    notices->Post(kDocument, NoticeLevel::Error, title, result.error().message);
  }
}

void ThemeStudio::Edit(ThemeTokens tokens) {
  if (!draft_ && !library_.IsOwn(services_.theme.ActiveId()) &&
      tokens.name == services_.theme.Loaded().name) {
    tokens.name = "My " + tokens.name;
  }
  draft_ = std::move(tokens);
  services_.theme.SetPreview(*draft_);
}

void ThemeStudio::Revert() {
  draft_.reset();
  held_.reset();
  Report("The theme cannot be read again", services_.theme.Reload());
}

VoidResult ThemeStudio::Activate(const std::string &theme_id) {
  MOSAIC_TRY(services_.theme.SetTheme(theme_id));
  draft_.reset();
  held_.reset();
  stop_ = 0u;
  return SaveThemeChoice(state_directory_, theme_id);
}

VoidResult ThemeStudio::Save() {
  const std::string &active = services_.theme.ActiveId();
  MOSAIC_TRY_ASSIGN(const std::string id,
                    library_.Save(Tokens(), library_.IsOwn(active) ? active : std::string()));
  return Activate(id);
}

VoidResult ThemeStudio::Export(const std::string &file) const {
  return ThemeLibrary::Export(Tokens(), file);
}

void ThemeStudio::Choose(std::string theme_id) {
  services_.unsaved.Guard({kDocument}, [this, theme_id = std::move(theme_id)] {
    Report("The theme cannot be used", Activate(theme_id));
  });
}

void ThemeStudio::AddFromFile() {
  const auto file = services_.dialogs->OpenFile({"Theme", "zip"}, {});
  if (!file) {
    Report("The theme was not added", std::unexpected(file.error()));
    return;
  }
  if (file->empty()) {
    return;
  }
  const auto added = library_.Add(*file);
  if (!added) {
    Report("The theme was not added", std::unexpected(added.error()));
    return;
  }
  Choose(*added);
}

void ThemeStudio::ExportToFile() {
  const auto file = services_.dialogs->SaveFile({"Theme", "zip"}, {}, ThemeIdOf(Tokens().name));
  if (!file) {
    Report("The theme was not exported", std::unexpected(file.error()));
    return;
  }
  if (file->empty()) {
    return;
  }
  const VoidResult exported = Export(*file);
  Report("The theme was not exported", exported);
  if (auto *notices = services_.app.Query<Notifications>(); exported && notices != nullptr) {
    notices->Post(kDocument, NoticeLevel::Success, "Theme exported", *file);
  }
}

void ThemeStudio::Heading(const char *title) const {
  ImGui::Dummy({0.0f, Px(4.0f)});
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(services_.theme.Current().colors.text_muted));
  ImGui::TextUnformatted(title);
  ImGui::PopStyleColor();
}

void ThemeStudio::Label(const char *label) const {
  const f32 start = ImGui::GetCursorPosX();
  const f32 width = ImGui::GetContentRegionAvail().x;
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(label);
  ImGui::SameLine();
  ImGui::SetCursorPosX(start + std::floor(width * kLabelPart));
  ImGui::SetNextItemWidth(-FLT_MIN);
}

void ThemeStudio::Slider(const char *label, f32 &value, f32 low, f32 high,
                         const char *format) const {
  Label(label);
  ImGui::PushID(label);
  f32 edited = value;
  // The number stands beside the slider, where the handle does not cover it.
  const f32 numbers = Px(kNumberWidth);
  const f32 end = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
  ImGui::SetNextItemWidth(-numbers);
  if (ImGui::SliderFloat("##value", &edited, low, high, "",
                         ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput) &&
      std::isfinite(edited)) {
    value = edited;
  }
  std::array<char, 32> text{};
  std::snprintf(text.data(), text.size(), format, static_cast<f64>(value));
  ImGui::SameLine(end - ImGui::CalcTextSize(text.data()).x);
  ImGui::TextUnformatted(text.data());
  ImGui::PopID();
}

void ThemeStudio::Color(const char *label, glm::vec4 &color, bool with_alpha) const {
  Label(label);
  ImGui::PushID(label);
  glm::vec4 edited = color;
  const ImGuiColorEditFlags flags =
      with_alpha ? ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf |
                       ImGuiColorEditFlags_DisplayHex
                 : ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_DisplayHex;
  if (ImGui::ColorEdit4("##color", &edited.x, flags)) {
    color = edited;
  }
  ImGui::PopID();
}

void ThemeStudio::Draw() {
  // A theme file that was read again meanwhile does not take unsaved changes away.
  if (draft_ && services_.theme.Loaded() != *draft_) {
    services_.theme.SetPreview(*draft_);
  }
  if (!open_) {
    return;
  }
  scale_ = ImGui::GetStyle().FontScaleMain;
  const ThemeTokens &theme = services_.theme.Current();
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const f32 margin = Px(24.0f);
  const f32 top = Px(54.0f);
  ImGui::SetNextWindowPos({display.x - Px(kWidth) - margin, top}, ImGuiCond_Appearing);
  ImGui::SetNextWindowSize(
      {Px(kWidth), std::max(std::min(display.y - top - margin, Px(760.0f)), Px(200.0f))});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(kPadding), Px(kPadding)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const bool visible =
      ImGui::Begin("Theme Studio###theme_studio", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings);
  ImGui::PopStyleVar(2);
  if (visible) {
    const ImVec2 min = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    DrawGlassSurface(*ImGui::GetWindowDrawList(), min, {min.x + size.x, min.y + size.y},
                     Px(theme.geometry.viewport_rounding_px), theme);
    DrawHeader();
    const f32 buttons = ImGui::GetFrameHeight() + 2.0f * ImGui::GetStyle().ItemSpacing.y;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(6.0f), Px(5.0f)));
    if (ImGui::BeginChild("values", {0.0f, -buttons}, ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground)) {
      ThemeTokens tokens = Tokens();
      DrawGradient(tokens);
      DrawBackdrop(tokens);
      DrawShape(tokens);
      DrawColors(tokens);
      if (tokens != Tokens()) {
        Edit(std::move(tokens));
      }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    DrawButtons();
  }
  ImGui::End();
}

void ThemeStudio::DrawHeader() {
  const f32 side = ImGui::GetFrameHeight();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(ICON_LC_PALETTE "  Theme Studio");
  ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - side);
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, 0.0f);
  if (ImGui::Button(ICON_LC_X, {side, side})) {
    open_ = false;
  }
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  DrawThemeList();

  Label("Name");
  std::array<char, 96> name{};
  const std::string &current = Tokens().name;
  std::memcpy(name.data(), current.data(), std::min(current.size(), name.size() - 1u));
  // A theme needs a name, so an empty one is not taken over.
  if (ImGui::InputText("##name", name.data(), name.size()) && name[0] != '\0') {
    ThemeTokens tokens = Tokens();
    tokens.name = name.data();
    Edit(std::move(tokens));
  }
}

void ThemeStudio::DrawThemeList() {
  ImGui::SetNextItemWidth(-FLT_MIN);
  const std::string label = Tokens().name + (draft_ ? "  (not saved)" : "");
  if (!ImGui::BeginCombo("##theme", label.c_str(), ImGuiComboFlags_HeightLarge)) {
    return;
  }
  if (ImGui::IsWindowAppearing()) {
    themes_ = services_.theme.Available();
  }
  for (const ThemeEntry &entry : themes_) {
    const bool active = entry.id == services_.theme.ActiveId();
    if (ImGui::Selectable((entry.name + "##" + entry.id).c_str(), active) && !active) {
      Choose(entry.id);
    }
  }
  if (services_.dialogs != nullptr) {
    ImGui::Separator();
    if (ImGui::Selectable(ICON_LC_FOLDER_INPUT "  Add from a file")) {
      AddFromFile();
    }
  }
  ImGui::EndCombo();
}

void ThemeStudio::DrawGradient(ThemeTokens &tokens) {
  ThemeTokens::Backdrop &backdrop = tokens.backdrop;
  ThemeGradient &gradient = backdrop.gradient;
  Heading("Gradient");
  stop_ = std::min(stop_, gradient.count - 1u);
  const ThemeGradient before = gradient;
  DrawField(gradient);

  FieldColor selected = held_.value_or(ToField(gradient.stops[stop_]));
  f32 percent = selected.brightness * 100.0f;
  const f32 shown = percent;
  Slider("Brightness", percent, 0.0f, 100.0f, "%.0f%%");
  if (percent != shown) {
    selected.brightness = percent / 100.0f;
    // Black has no hue, so it is kept for as long as the slider is held.
    held_ = selected;
    gradient.stops[stop_] = FromField(selected);
  } else if (!ImGui::IsAnyItemActive()) {
    held_.reset();
  }

  f32 angle = std::fmod(backdrop.gradient_angle_deg + 720.0f, 360.0f);
  const f32 angle_shown = angle;
  Slider("Angle", angle, 0.0f, 360.0f, "%.0f\xC2\xB0");
  if (angle != angle_shown) {
    backdrop.gradient_angle_deg = angle;
  }
  if (gradient.count == 2u) {
    if (ImGui::Button(ICON_LC_PLUS "  Third color", {-FLT_MIN, 0.0f})) {
      AddStop(gradient);
      stop_ = 1u;
      held_.reset();
    }
  } else if (ImGui::Button(ICON_LC_MINUS "  Remove the selected color", {-FLT_MIN, 0.0f})) {
    RemoveStop(gradient, stop_);
    stop_ = 0u;
    held_.reset();
  }
  if (tokens.polarity == ThemePolarity::Dark) {
    if (gradient != before) {
      backdrop.workspace_gradients = false; // or the change could not be seen
    }
    ImGui::Checkbox("Every workspace has its own", &backdrop.workspace_gradients);
    ImGui::SetItemTooltip("The gradients of the workspaces take the place of this one");
  }
}

void ThemeStudio::DrawField(ThemeGradient &gradient) {
  const ThemeTokens &theme = services_.theme.Current();
  const f32 radius = Px(kDotRadius);
  const ImVec2 size(ImGui::GetContentRegionAvail().x, Px(kFieldHeight));
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const ImVec2 max(min.x + size.x, min.y + size.y);
  // The dots stay inside, whatever their color.
  const ImVec2 inner_min(min.x + radius, min.y + radius);
  const ImVec2 inner(size.x - 2.0f * radius, size.y - 2.0f * radius);
  const auto dot_at = [&](u32 stop) {
    const FieldColor field = held_ && stop == stop_ ? *held_ : ToField(gradient.stops[stop]);
    return ImVec2(inner_min.x + field.position.x * inner.x,
                  inner_min.y + field.position.y * inner.y);
  };

  ImGui::InvisibleButton("##field", size);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  if (ImGui::IsItemActivated()) {
    f32 nearest = FLT_MAX;
    for (u32 stop = 0u; stop < gradient.count; ++stop) {
      const ImVec2 dot = dot_at(stop);
      const f32 distance =
          (dot.x - mouse.x) * (dot.x - mouse.x) + (dot.y - mouse.y) * (dot.y - mouse.y);
      // Dots can lie on each other; the selected one is on top.
      if (distance < nearest || (distance == nearest && stop == stop_)) {
        nearest = distance;
        stop_ = stop;
      }
    }
    held_ = ToField(gradient.stops[stop_]);
  }
  if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
    held_->position = {std::clamp((mouse.x - inner_min.x) / inner.x, 0.0f, 1.0f),
                       std::clamp((mouse.y - inner_min.y) / inner.y, 0.0f, 1.0f)};
    gradient.stops[stop_] = FromField(*held_);
  }

  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  // Lighter than dark stops are, so that their hues can be told apart.
  const f32 brightness = theme.polarity == ThemePolarity::Dark ? 0.55f : 0.95f;
  constexpr u32 kColumns = 24u;
  for (u32 i = 0u; i < kColumns; ++i) {
    const auto color = [&](u32 column, f32 y) {
      return ToImU32(FromField(
          {.position = {static_cast<f32>(column) / kColumns, y}, .brightness = brightness}));
    };
    const f32 left = min.x + size.x * static_cast<f32>(i) / kColumns;
    const f32 right = min.x + size.x * static_cast<f32>(i + 1u) / kColumns;
    draw_list.AddRectFilledMultiColor({left, min.y}, {right, max.y}, color(i, 0.0f),
                                      color(i + 1u, 0.0f), color(i + 1u, 1.0f), color(i, 1.0f));
  }
  draw_list.AddRect(min, max, ToImU32(theme.glass_overlays.border));

  const ImU32 ring = IM_COL32(255, 255, 255, 235);
  const ImU32 edge = IM_COL32(0, 0, 0, 130);
  for (u32 stop = 1u; stop < gradient.count; ++stop) {
    draw_list.AddLine(dot_at(stop - 1u), dot_at(stop), IM_COL32(255, 255, 255, 110), Px(1.5f));
  }
  const auto draw_dot = [&](u32 stop) {
    const ImVec2 dot = dot_at(stop);
    const f32 of_dot = stop == stop_ ? radius : radius * 0.75f;
    draw_list.AddCircleFilled(dot, of_dot + Px(1.0f), edge);
    draw_list.AddCircleFilled(dot, of_dot, ring);
    draw_list.AddCircleFilled(dot, of_dot - Px(2.0f), ToImU32(gradient.stops[stop]));
  };
  for (u32 stop = 0u; stop < gradient.count; ++stop) {
    if (stop != stop_) {
      draw_dot(stop);
    }
  }
  draw_dot(stop_);
}

void ThemeStudio::DrawBackdrop(ThemeTokens &tokens) {
  ThemeTokens::Backdrop &backdrop = tokens.backdrop;
  Heading("Window");
  Label("Behind it");
  int effect = static_cast<int>(backdrop.os_effect);
  if (ImGui::Combo("##effect", &effect, "Nothing\0Acrylic\0Mica\0")) {
    backdrop.os_effect = static_cast<OsBackdrop>(effect);
  }
  f32 opacity = backdrop.tint_opacity * 100.0f;
  const f32 opacity_shown = opacity;
  Slider("Opacity", opacity, 0.0f, 100.0f, "%.0f%%");
  if (opacity != opacity_shown) {
    backdrop.tint_opacity = opacity / 100.0f;
  }
  f32 grain = backdrop.noise_grain * 1000.0f;
  const f32 grain_shown = grain;
  Slider("Grain", grain, 0.0f, 100.0f, "%.0f");
  if (grain != grain_shown) {
    backdrop.noise_grain = grain / 1000.0f;
  }
  ImGui::Checkbox("Grey without the focus", &backdrop.grey_out_inactive);

  Heading("Drifting light");
  f32 intensity = backdrop.light_intensity * 100.0f;
  const f32 intensity_shown = intensity;
  Slider("Strength", intensity, 0.0f, 100.0f, "%.0f%%");
  if (intensity != intensity_shown) {
    backdrop.light_intensity = intensity / 100.0f;
  }
  Slider("Speed", backdrop.light_speed, 0.0f, 4.0f, "%.1fx");
  constexpr std::array kLights = {"First light", "Second light", "Third light"};
  for (u32 i = 0u; i < backdrop.lights.count; ++i) {
    Color(kLights[i], backdrop.lights.stops[i], false);
  }

  Heading("Glass");
  Slider("Blur", tokens.glass_overlays.blur_radius_px, 0.0f, 64.0f, "%.0f px");
  Color("Surface", tokens.glass_overlays.surface, true);
  Color("Border", tokens.glass_overlays.border, true);
}

void ThemeStudio::DrawShape(ThemeTokens &tokens) {
  ThemeTokens::Geometry &geometry = tokens.geometry;
  Heading("Shape");
  Slider("Gaps", geometry.content_gap_px, 0.0f, 32.0f, "%.0f px");
  Slider("Viewport corners", geometry.viewport_rounding_px, 0.0f, 32.0f, "%.0f px");
  Slider("Panel corners", geometry.panel_rounding_px, 0.0f, 32.0f, "%.0f px");
  Slider("Control corners", geometry.control_rounding_px, 0.0f, 16.0f, "%.0f px");
  f32 density = geometry.density * 100.0f;
  const f32 density_shown = density;
  Slider("Room in controls", density, 60.0f, 150.0f, "%.0f%%");
  if (density != density_shown) {
    geometry.density = density / 100.0f;
  }
}

void ThemeStudio::DrawColors(ThemeTokens &tokens) {
  Heading("Colors");
  Label("Kind");
  int polarity = static_cast<int>(tokens.polarity);
  if (ImGui::Combo("##polarity", &polarity, "Dark\0Light\0")) {
    tokens.polarity = static_cast<ThemePolarity>(polarity);
  }
  Color("Accent", tokens.colors.accent);
  Color("Accent, pointed at", tokens.colors.accent_hover);
  Color("Text", tokens.colors.text_primary);
  Color("Quiet text", tokens.colors.text_muted);
  Color("Success", tokens.colors.success);
  Color("Warning", tokens.colors.warning);
  Color("Danger", tokens.colors.danger);

  Heading("Axes and charts");
  Color("X axis", tokens.colors.axis_x);
  Color("Y axis", tokens.colors.axis_y);
  Color("Z axis", tokens.colors.axis_z);
  Label("Charts");
  for (size_t i = 0u; i < tokens.colors.chart.size(); ++i) {
    ImGui::PushID(static_cast<int>(i));
    if (i > 0u) {
      ImGui::SameLine(0.0f, Px(4.0f));
    }
    glm::vec4 color = tokens.colors.chart[i];
    if (ImGui::ColorEdit4("##chart", &color.x,
                          ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoInputs |
                              ImGuiColorEditFlags_DisplayHex)) {
      tokens.colors.chart[i] = color;
    }
    ImGui::PopID();
  }
}

void ThemeStudio::DrawButtons() {
  const ThemeTokens &tokens = Tokens();
  const f32 contrast = WorstTextContrast(tokens);
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  const f32 side = ImGui::GetFrameHeight();
  const bool unreadable = contrast < kReadableContrast;
  const f32 room = ImGui::GetContentRegionAvail().x - (unreadable ? side : 0.0f);
  const f32 width = std::floor((room - 2.0f * gap) / 3.0f);
  if (unreadable) {
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(services_.theme.Current().colors.warning));
    ImGui::TextUnformatted(ICON_LC_TRIANGLE_ALERT);
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("Text is hard to read: its contrast is %.1f to 1, and should be %.1f",
                          static_cast<f64>(contrast), static_cast<f64>(kReadableContrast));
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorPosX(ImGui::GetStyle().WindowPadding.x + side);
  }
  ImGui::BeginDisabled(!draft_);
  if (ImGui::Button("Revert", {width, 0.0f})) {
    Revert();
  }
  ImGui::SameLine();
  if (ImGui::Button("Save", {width, 0.0f})) {
    Report("The theme was not saved", Save());
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(services_.dialogs == nullptr);
  if (ImGui::Button("Export", {width, 0.0f})) {
    ExportToFile();
  }
  ImGui::EndDisabled();
  ImGui::SetItemTooltip("Writes a .zip that others can add to their editor");
}

} // namespace mosaic::editor
