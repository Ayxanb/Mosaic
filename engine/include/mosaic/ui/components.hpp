#pragma once

#include <string>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/asset_guid.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::ecs {

/// Screen-space widget rectangle. Unstyled by default (zero hardcoded theme colors or sizes);
/// anchor is a fraction of the parent (or viewport), pivot a fraction of this rect, offset_px and
/// size_px are pixels. fill in [0, 1] crops from the right, clip_to scissors to another widget.
struct UIRectComponent {
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  glm::vec2 offset_px = {0.0f, 0.0f};
  glm::vec2 size_px = {0.0f, 0.0f};
  glm::vec4 color = {0.0f, 0.0f, 0.0f, 0.0f};
  assets::AssetRef texture_path;
  f32 fill = 1.0f;
  i32 layer = 0;
  /// Optional pre-resolved texture handle/slot (0 = none). Headless-safe plain u32.
  u32 tex_slot = 0u;
  ecs::Entity clip_to = ecs::InvalidEntity;
  std::string style_class;
};

/// Screen-space text placed like UIRectComponent, or at its UILayoutBoxComponent position once
/// arranged. Unstyled by default; font_size is in logical pixels (0 = inherit from stylesheet).
struct TextComponent {
  std::string text;
  assets::AssetRef font_path;
  glm::vec4 color = {0.0f, 0.0f, 0.0f, 0.0f};
  f32 font_size = 0.0f;
  glm::vec2 position = {0.0f, 0.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  i32 layer = 0;
  f32 outline = 0.0f; ///< Width in pixels of the outline around the text; 0 draws none.
  glm::vec4 outline_color = {0.0f, 0.0f, 0.0f, 0.0f};
  ecs::Entity clip_to = ecs::InvalidEntity;
  glm::vec2 desired_size_px = {0.0f, 0.0f}; ///< Zero measures the text.
  std::string style_class;
};

/// Screen-space button placed like UIRectComponent. Unstyled by default (zero hardcoded theme
/// colors or sizes); hovered, pressed, and was_down are written by StepUI.
struct ButtonComponent {
  std::string text;
  assets::AssetRef font_path;
  f32 font_size = 0.0f;
  glm::vec4 normal_color = {0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 hover_color = {0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 press_color = {0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec2 position = {0.0f, 0.0f};
  glm::vec2 size_px = {0.0f, 0.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  i32 layer = 0;
  bool active = true;
  bool hovered = false;
  bool pressed = false;
  bool was_down = false;
  std::string style_class;
};

/// Screen-space background rectangle. Unstyled by default; nine_slice is the unstretched border in
/// pixels and texels (0 stretches the whole texture); border is an outline width in pixels.
struct PanelComponent {
  glm::vec2 position = {0.0f, 0.0f};
  glm::vec2 size_px = {0.0f, 0.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  glm::vec4 bg_color = {0.0f, 0.0f, 0.0f, 0.0f};
  assets::AssetRef texture_path;
  f32 border = 0.0f;
  glm::vec4 border_color = {0.0f, 0.0f, 0.0f, 0.0f};
  f32 nine_slice = 0.0f;
  i32 layer = 0;
  /// Optional pre-resolved texture handle/slot (0 = none). Headless-safe plain u32.
  u32 tex_slot = 0u;
  /// Texel size of tex_slot, which nine-slicing needs; a resolved texture_path supplies its own.
  glm::vec2 tex_size_px = {0.0f, 0.0f};
  std::string style_class;
};

/// Widget hierarchy as sibling lists. The caller keeps the links and depth consistent: containers
/// are measured bottom-up in decreasing depth and arranged top-down in increasing depth.
struct UINodeComponent {
  ecs::Entity parent = ecs::InvalidEntity;
  ecs::Entity first_child = ecs::InvalidEntity;
  ecs::Entity next_sibling = ecs::InvalidEntity;
  u32 depth = 0;
};

enum class UIAlignment : u8 { Fill = 0, Start = 1, Center = 2, End = 3 };

/// How a child sits in its box container. padding is left, top, right, bottom in pixels. A positive
/// fill weight along the box's axis shares the leftover space by weight instead of using the
/// desired size.
struct UISlotComponent {
  glm::vec4 padding = {0.0f, 0.0f, 0.0f, 0.0f};
  UIAlignment h_align = UIAlignment::Fill;
  UIAlignment v_align = UIAlignment::Fill;
  f32 fill_h = 0.0f;
  f32 fill_v = 0.0f;
  glm::vec2 local_offset = {0.0f, 0.0f};
};

/// Result of 2-pass UI layout (MeasureUI + ArrangeUI). Layout writes only here; authored widget
/// rects remain untouched.
struct UILayoutBoxComponent {
  glm::vec2 desired_size = {0.0f, 0.0f};
  glm::vec2 measured_size = {0.0f, 0.0f};
  glm::vec2 computed_pos = {0.0f, 0.0f};
  glm::vec2 computed_size = {0.0f, 0.0f};
  bool arranged = false; ///< A container placed this widget, even if at zero size.
};

/// Root rectangle of a UI tree, written to the entity's UILayoutBoxComponent, which it needs. A
/// zero explicit_size takes the viewport.
struct UICanvasComponent {
  glm::vec2 explicit_size = {0.0f, 0.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  glm::vec2 offset_px = {0.0f, 0.0f};
};

/// Stacks the children top to bottom, spacing pixels apart. The entity needs UINodeComponent and
/// UILayoutBoxComponent.
struct UIVerticalBoxComponent {
  f32 spacing = 0.0f;
  std::string style_class;
};

/// As UIVerticalBoxComponent, left to right.
struct UIHorizontalBoxComponent {
  f32 spacing = 0.0f;
  std::string style_class;
};

/// Arranges children in a row-major grid of `columns` columns. Needs UINodeComponent and
/// UILayoutBoxComponent.
struct UIGridBoxComponent {
  u32 columns = 1u;
  f32 h_spacing = 0.0f;
  f32 v_spacing = 0.0f;
  bool uniform_cells = true;
  std::string style_class;
};

/// Scrollable viewport container that offsets its children by -scroll_offset and tracks
/// content_size. Needs UINodeComponent and UILayoutBoxComponent.
struct UIScrollBoxComponent {
  glm::vec2 scroll_offset = {0.0f, 0.0f};
  glm::vec2 content_size = {0.0f, 0.0f};
  bool scroll_x = false;
  bool scroll_y = true;
  f32 wheel_step_px = 0.0f;
  std::string style_class;
};

/// Marks a widget as participating in keyboard/click focus traversal.
struct UIFocusableComponent {
  i32 tab_index = 0;
  bool enabled = true;
  bool focused = false;
};

/// Retained toggle checkbox control. Unstyled by default.
struct UICheckboxComponent {
  std::string label;
  bool checked = false;
  bool active = true;
  bool hovered = false;
  bool pressed = false;
  bool was_down = false;
  glm::vec2 position = {0.0f, 0.0f};
  glm::vec2 size_px = {0.0f, 0.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  glm::vec4 box_color = {0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 check_color = {0.0f, 0.0f, 0.0f, 0.0f};
  i32 layer = 0;
  std::string style_class;
};

/// Retained horizontal slider control in [min_value, max_value]. Unstyled by default.
struct UISliderComponent {
  f32 value = 0.0f;
  f32 min_value = 0.0f;
  f32 max_value = 1.0f;
  f32 step = 0.0f;
  bool active = true;
  bool hovered = false;
  bool dragging = false;
  bool was_down = false;
  glm::vec2 position = {0.0f, 0.0f};
  glm::vec2 size_px = {0.0f, 0.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  glm::vec4 track_color = {0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 fill_color = {0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 thumb_color = {0.0f, 0.0f, 0.0f, 0.0f};
  i32 layer = 0;
  std::string style_class;
};

/// Retained single-line UTF-8 + IME text input control. Unstyled by default.
struct UITextInputComponent {
  std::string text;
  std::string placeholder;
  std::string composition_text;
  i32 composition_start = 0;
  i32 composition_length = 0;
  bool composing = false;
  u32 cursor_byte = 0u;
  u32 max_bytes = 0u; ///< 0 = unlimited.
  bool active = true;
  bool hovered = false;
  bool submitted = false;
  glm::vec2 position = {0.0f, 0.0f};
  glm::vec2 size_px = {0.0f, 0.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  glm::vec4 bg_color = {0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 text_color = {0.0f, 0.0f, 0.0f, 0.0f};
  f32 font_size = 0.0f;
  assets::AssetRef font_path;
  i32 layer = 0;
  std::string style_class;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UIRectComponent)
MOSAIC_REFLECT_FIELD(anchor)
MOSAIC_REFLECT_FIELD(pivot)
MOSAIC_REFLECT_FIELD(offset_px)
MOSAIC_REFLECT_FIELD(size_px)
MOSAIC_REFLECT_FIELD_AS(color, Color)
MOSAIC_REFLECT_FIELD_META(texture_path, .asset = "texture")
MOSAIC_REFLECT_FIELD(fill)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::TextComponent)
MOSAIC_REFLECT_FIELD(text)
MOSAIC_REFLECT_FIELD_META(font_path, .asset = "font")
MOSAIC_REFLECT_FIELD_AS(color, Color)
MOSAIC_REFLECT_FIELD(font_size)
MOSAIC_REFLECT_FIELD(position)
MOSAIC_REFLECT_FIELD(anchor)
MOSAIC_REFLECT_FIELD(pivot)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD(outline)
MOSAIC_REFLECT_FIELD_AS(outline_color, Color)
MOSAIC_REFLECT_FIELD(desired_size_px)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::ButtonComponent)
MOSAIC_REFLECT_FIELD(text)
MOSAIC_REFLECT_FIELD_META(font_path, .asset = "font")
MOSAIC_REFLECT_FIELD(font_size)
MOSAIC_REFLECT_FIELD_AS(normal_color, Color)
MOSAIC_REFLECT_FIELD_AS(hover_color, Color)
MOSAIC_REFLECT_FIELD_AS(press_color, Color)
MOSAIC_REFLECT_FIELD(position)
MOSAIC_REFLECT_FIELD(size_px)
MOSAIC_REFLECT_FIELD(anchor)
MOSAIC_REFLECT_FIELD(pivot)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::PanelComponent)
MOSAIC_REFLECT_FIELD(position)
MOSAIC_REFLECT_FIELD(size_px)
MOSAIC_REFLECT_FIELD(anchor)
MOSAIC_REFLECT_FIELD(pivot)
MOSAIC_REFLECT_FIELD_AS(bg_color, Color)
MOSAIC_REFLECT_FIELD_META(texture_path, .asset = "texture")
MOSAIC_REFLECT_FIELD(border)
MOSAIC_REFLECT_FIELD_AS(border_color, Color)
MOSAIC_REFLECT_FIELD(nine_slice)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UINodeComponent)
MOSAIC_REFLECT_FIELD(parent)
MOSAIC_REFLECT_FIELD(first_child)
MOSAIC_REFLECT_FIELD(next_sibling)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UISlotComponent)
MOSAIC_REFLECT_FIELD(padding)
MOSAIC_REFLECT_FIELD(h_align)
MOSAIC_REFLECT_FIELD(v_align)
MOSAIC_REFLECT_FIELD(fill_h)
MOSAIC_REFLECT_FIELD(fill_v)
MOSAIC_REFLECT_FIELD(local_offset)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UILayoutBoxComponent)
MOSAIC_REFLECT_FIELD(desired_size)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UICanvasComponent)
MOSAIC_REFLECT_FIELD(explicit_size)
MOSAIC_REFLECT_FIELD(anchor)
MOSAIC_REFLECT_FIELD(pivot)
MOSAIC_REFLECT_FIELD(offset_px)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UIVerticalBoxComponent)
MOSAIC_REFLECT_FIELD(spacing)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UIHorizontalBoxComponent)
MOSAIC_REFLECT_FIELD(spacing)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UIGridBoxComponent)
MOSAIC_REFLECT_FIELD(columns)
MOSAIC_REFLECT_FIELD(h_spacing)
MOSAIC_REFLECT_FIELD(v_spacing)
MOSAIC_REFLECT_FIELD(uniform_cells)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UIScrollBoxComponent)
MOSAIC_REFLECT_FIELD(scroll_offset)
MOSAIC_REFLECT_FIELD(scroll_x)
MOSAIC_REFLECT_FIELD(scroll_y)
MOSAIC_REFLECT_FIELD(wheel_step_px)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UIFocusableComponent)
MOSAIC_REFLECT_FIELD(tab_index)
MOSAIC_REFLECT_FIELD(enabled)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UICheckboxComponent)
MOSAIC_REFLECT_FIELD(label)
MOSAIC_REFLECT_FIELD(checked)
MOSAIC_REFLECT_FIELD(active)
MOSAIC_REFLECT_FIELD(position)
MOSAIC_REFLECT_FIELD(size_px)
MOSAIC_REFLECT_FIELD(anchor)
MOSAIC_REFLECT_FIELD(pivot)
MOSAIC_REFLECT_FIELD_AS(box_color, Color)
MOSAIC_REFLECT_FIELD_AS(check_color, Color)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UISliderComponent)
MOSAIC_REFLECT_FIELD(value)
MOSAIC_REFLECT_FIELD(min_value)
MOSAIC_REFLECT_FIELD(max_value)
MOSAIC_REFLECT_FIELD(step)
MOSAIC_REFLECT_FIELD(active)
MOSAIC_REFLECT_FIELD(position)
MOSAIC_REFLECT_FIELD(size_px)
MOSAIC_REFLECT_FIELD(anchor)
MOSAIC_REFLECT_FIELD(pivot)
MOSAIC_REFLECT_FIELD_AS(track_color, Color)
MOSAIC_REFLECT_FIELD_AS(fill_color, Color)
MOSAIC_REFLECT_FIELD_AS(thumb_color, Color)
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::UITextInputComponent)
MOSAIC_REFLECT_FIELD(text)
MOSAIC_REFLECT_FIELD(placeholder)
MOSAIC_REFLECT_FIELD(max_bytes)
MOSAIC_REFLECT_FIELD(active)
MOSAIC_REFLECT_FIELD(position)
MOSAIC_REFLECT_FIELD(size_px)
MOSAIC_REFLECT_FIELD(anchor)
MOSAIC_REFLECT_FIELD(pivot)
MOSAIC_REFLECT_FIELD_AS(bg_color, Color)
MOSAIC_REFLECT_FIELD_AS(text_color, Color)
MOSAIC_REFLECT_FIELD(font_size)
MOSAIC_REFLECT_FIELD_META(font_path, .asset = "font")
MOSAIC_REFLECT_FIELD(layer)
MOSAIC_REFLECT_FIELD(style_class)
MOSAIC_REFLECT_END()
