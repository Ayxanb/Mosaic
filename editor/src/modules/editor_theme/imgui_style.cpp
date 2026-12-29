#include "modules/editor_theme/imgui_style.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include <IconsLucide.h>
#include <imgui_freetype.h>

#include <mosaic/assets/assets.hpp>

#include "rhi_imgui/imgui_renderer.hpp"

namespace mosaic::editor {

namespace {

// Lucide draws on the baseline and fills its em, while the capitals of the text fonts are centered
// in the line at about 0.3 of the size above the baseline. This share of the size moves an icon's
// center down to theirs.
constexpr f32 kIconDrop = 0.2f;

// Text fonts have private use glyphs of their own, which would hide the icons.
constexpr ImWchar kIconRange[] = {ICON_MIN_LC, ICON_MAX_LC, 0};

struct FontFile {
  std::string path{};
  std::vector<u8> bytes{};
};

[[nodiscard]] Result<FontFile> ReadFont(const Assets &assets, const std::string &path) {
  MOSAIC_TRY_ASSIGN(std::vector<u8> bytes, assets.ReadBytes(path));
  // ImGui asserts on anything smaller.
  if (bytes.size() <= 100u) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, std::format("{}: not a font", path)});
  }
  return FontFile{path, std::move(bytes)};
}

[[nodiscard]] Result<ImFont *> AddFile(const FontFile &file, ImFontConfig config) {
  void *data = ImGui::MemAlloc(file.bytes.size()); // the atlas frees it
  std::memcpy(data, file.bytes.data(), file.bytes.size());
  config.FontLoaderFlags = ImGuiFreeTypeLoaderFlags_LightHinting;
  ImFont *font = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
      data, static_cast<int>(file.bytes.size()), config.SizePixels, &config);
  if (font == nullptr) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, std::format("{}: not a usable font", file.path)});
  }
  return font;
}

[[nodiscard]] Result<ImFont *> AddWithIcons(const FontFile &text, const FontFile &icons, f32 size) {
  ImFontConfig text_config;
  text_config.SizePixels = size;
  text_config.GlyphExcludeRanges = kIconRange;
  MOSAIC_TRY_ASSIGN(ImFont *const font, AddFile(text, text_config));

  ImFontConfig icon_config;
  icon_config.SizePixels = size;
  icon_config.MergeMode = true;
  icon_config.DstFont = font;
  icon_config.GlyphOffset.y = size * kIconDrop;
  MOSAIC_TRY(AddFile(icons, icon_config));
  return font;
}

void SetColors(ImVec4 *colors, const ThemeTokens &tokens) {
  const bool dark = tokens.polarity == ThemePolarity::Dark;
  // White over a dark theme, black over a light one.
  const auto veil = [dark](f32 alpha) {
    const f32 value = dark ? 1.0f : 0.0f;
    return ImVec4(value, value, value, alpha);
  };
  const auto fade = [](const glm::vec4 &color, f32 alpha) {
    return ImVec4(color.r, color.g, color.b, alpha);
  };
  const ImVec4 clear(0.0f, 0.0f, 0.0f, 0.0f);
  const ImVec4 accent = ToImVec4(tokens.colors.accent);
  const ImVec4 accent_hover = ToImVec4(tokens.colors.accent_hover);
  const glm::vec4 &tint = tokens.colors.accent;

  colors[ImGuiCol_Text] = ToImVec4(tokens.colors.text_primary);
  colors[ImGuiCol_TextDisabled] = ToImVec4(tokens.colors.text_muted);
  colors[ImGuiCol_WindowBg] = clear;
  colors[ImGuiCol_ChildBg] = clear;
  // Menus and tooltips have no blurred card under them, so they are close to opaque.
  colors[ImGuiCol_PopupBg] =
      fade(tokens.glass_overlays.surface, std::max(tokens.glass_overlays.surface.a, 0.96f));
  colors[ImGuiCol_Border] = veil(0.12f);
  colors[ImGuiCol_BorderShadow] = clear;
  colors[ImGuiCol_FrameBg] = veil(0.06f);
  colors[ImGuiCol_FrameBgHovered] = veil(0.11f);
  colors[ImGuiCol_FrameBgActive] = fade(tint, 0.26f);
  colors[ImGuiCol_TitleBg] = clear;
  colors[ImGuiCol_TitleBgActive] = clear;
  colors[ImGuiCol_TitleBgCollapsed] = clear;
  colors[ImGuiCol_MenuBarBg] = clear;
  colors[ImGuiCol_ScrollbarBg] = clear;
  colors[ImGuiCol_ScrollbarGrab] = veil(0.15f);
  colors[ImGuiCol_ScrollbarGrabHovered] = veil(0.24f);
  colors[ImGuiCol_ScrollbarGrabActive] = fade(tint, 0.58f);
  colors[ImGuiCol_CheckMark] = accent;
  colors[ImGuiCol_CheckboxSelectedBg] = fade(tint, 0.26f);
  colors[ImGuiCol_SliderGrab] = accent;
  colors[ImGuiCol_SliderGrabActive] = accent_hover;
  colors[ImGuiCol_Button] = veil(0.08f);
  colors[ImGuiCol_ButtonHovered] = veil(0.14f);
  colors[ImGuiCol_ButtonActive] = fade(tint, 0.38f);
  colors[ImGuiCol_Header] = veil(0.06f);
  colors[ImGuiCol_HeaderHovered] = veil(0.11f);
  colors[ImGuiCol_HeaderActive] = fade(tint, 0.26f);
  colors[ImGuiCol_Separator] = veil(0.11f);
  colors[ImGuiCol_SeparatorHovered] = fade(tint, 0.55f);
  colors[ImGuiCol_SeparatorActive] = accent;
  colors[ImGuiCol_ResizeGrip] = veil(0.08f);
  colors[ImGuiCol_ResizeGripHovered] = fade(tint, 0.45f);
  colors[ImGuiCol_ResizeGripActive] = fade(tint, 0.75f);
  colors[ImGuiCol_InputTextCursor] = ToImVec4(tokens.colors.text_primary);
  colors[ImGuiCol_TabHovered] = veil(0.11f);
  colors[ImGuiCol_Tab] = clear;
  colors[ImGuiCol_TabSelected] = veil(0.07f);
  colors[ImGuiCol_TabSelectedOverline] = accent;
  colors[ImGuiCol_TabDimmed] = clear;
  colors[ImGuiCol_TabDimmedSelected] = veil(0.04f);
  colors[ImGuiCol_TabDimmedSelectedOverline] = veil(0.16f);
  colors[ImGuiCol_DockingPreview] = fade(tint, 0.35f);
  colors[ImGuiCol_DockingEmptyBg] = clear;
  colors[ImGuiCol_PlotLines] = accent;
  colors[ImGuiCol_PlotLinesHovered] = accent_hover;
  colors[ImGuiCol_PlotHistogram] = accent;
  colors[ImGuiCol_PlotHistogramHovered] = accent_hover;
  colors[ImGuiCol_TableHeaderBg] = veil(0.05f);
  colors[ImGuiCol_TableBorderStrong] = veil(0.12f);
  colors[ImGuiCol_TableBorderLight] = veil(0.06f);
  colors[ImGuiCol_TableRowBg] = clear;
  colors[ImGuiCol_TableRowBgAlt] = veil(0.025f);
  colors[ImGuiCol_TextLink] = accent_hover;
  colors[ImGuiCol_TextSelectedBg] = fade(tint, 0.35f);
  colors[ImGuiCol_TreeLines] = veil(0.12f);
  colors[ImGuiCol_DragDropTarget] = accent;
  colors[ImGuiCol_DragDropTargetBg] = fade(tint, 0.12f);
  colors[ImGuiCol_UnsavedMarker] = ToImVec4(tokens.colors.warning);
  colors[ImGuiCol_NavCursor] = accent;
  colors[ImGuiCol_NavWindowingHighlight] = fade(tint, 0.70f);
  colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.30f);
  colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, dark ? 0.45f : 0.25f);
  static_assert(ImGuiCol_COUNT == 63, "a new ImGui color needs a value here");
}

} // namespace

Result<EditorFonts> LoadEditorFonts(const Assets &assets,
                                    const ThemeTokens::Typography &typography) {
  // Everything is read before the atlas changes, so that a missing file adds no font.
  MOSAIC_TRY_ASSIGN(const FontFile ui, ReadFont(assets, typography.ui_font));
  MOSAIC_TRY_ASSIGN(const FontFile bold, ReadFont(assets, typography.ui_font_bold));
  MOSAIC_TRY_ASSIGN(const FontFile mono, ReadFont(assets, typography.mono_font));
  MOSAIC_TRY_ASSIGN(const FontFile icons, ReadFont(assets, typography.icon_font));

  EditorFonts fonts;
  MOSAIC_TRY_ASSIGN(fonts.ui, AddWithIcons(ui, icons, typography.base_size_px));
  MOSAIC_TRY_ASSIGN(fonts.ui_bold, AddWithIcons(bold, icons, typography.base_size_px));
  MOSAIC_TRY_ASSIGN(fonts.mono, AddWithIcons(mono, icons, typography.base_size_px));
  ImGui::GetIO().FontDefault = fonts.ui;
  return fonts;
}

void ApplyEditorStyle(const ThemeTokens &tokens, f32 ui_scale) {
  // Built from a fresh style every time, so that nothing accumulates.
  ImGuiStyle style;
  const ThemeTokens::Geometry &geometry = tokens.geometry;
  const auto room = [&geometry](f32 x, f32 y) {
    return ImVec2(x * geometry.density, y * geometry.density);
  };
  style.WindowPadding = room(10.0f, 10.0f);
  style.FramePadding = room(10.0f, 6.0f);
  style.CellPadding = room(6.0f, 4.0f);
  style.ItemSpacing = room(8.0f, 6.0f);
  style.ItemInnerSpacing = room(6.0f, 4.0f);
  style.WindowRounding = geometry.viewport_rounding_px;
  style.PopupRounding = geometry.viewport_rounding_px;
  style.ChildRounding = geometry.panel_rounding_px;
  style.FrameRounding = geometry.control_rounding_px;
  style.GrabRounding = geometry.control_rounding_px;
  style.TabRounding = geometry.control_rounding_px;
  style.MenuItemRounding = geometry.control_rounding_px;
  style.ScrollbarRounding = geometry.control_rounding_px;
  style.DragDropTargetRounding = geometry.control_rounding_px;
  style.ScrollbarSize = 12.0f;
  style.WindowBorderSize = 1.0f;
  style.FrameBorderSize = 1.0f;
  style.DockingSeparatorSize = geometry.content_gap_px;
  style.DisabledAlpha = 0.5f;
  style.DockingNodeHasCloseButton = false; // every tab has its own
  style.ScaleAllSizes(ui_scale);
  // Scaling truncates, which would remove the hairlines below a scale of 1.
  for (f32 *border : {&style.WindowBorderSize, &style.ChildBorderSize, &style.PopupBorderSize,
                      &style.FrameBorderSize})
    *border = std::max(*border, 1.0f);

  style.FontSizeBase = tokens.typography.base_size_px;
  style.FontScaleMain = ui_scale;
  SetColors(style.Colors, tokens);
  ImGui::GetStyle() = style;
}

void DrawGlassSurface(ImDrawList &draw_list, ImVec2 min, ImVec2 max, f32 rounding,
                      const ThemeTokens &tokens, f32 alpha) {
  const f32 a = std::clamp(alpha, 0.0f, 1.0f);
  if (a <= 0.005f) {
    return;
  }
  // A window's own clip rectangle is inset by part of its padding; the card covers [min, max].
  draw_list.PushClipRect(min, max);
  const ImU32 tint = ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, a));
  draw_list.AddImageRounded(kBackdropTexture, min, max, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                            tint, rounding);
  glm::vec4 surface = tokens.glass_overlays.surface;
  surface.a *= a;
  glm::vec4 border = tokens.glass_overlays.border;
  border.a *= a;
  draw_list.AddRectFilled(min, max, ToImU32(surface), rounding);
  draw_list.AddRect(min, max, ToImU32(border), rounding);
  draw_list.PopClipRect();
}

ImU32 ToImU32(const glm::vec4 &color) noexcept {
  return ImGui::ColorConvertFloat4ToU32(ToImVec4(color));
}

ImVec4 ToImVec4(const glm::vec4 &color) noexcept { return {color.r, color.g, color.b, color.a}; }

} // namespace mosaic::editor
