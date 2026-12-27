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
/// colors or sizes); hovered, pressed, and was_down are written by UpdateUILayoutAndButtons.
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
/// are laid out in increasing depth.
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

/// Result of UI layout. Layout writes only here; the authored widget rects stay as they are.
struct UILayoutBoxComponent {
  glm::vec2 desired_size = {0.0f, 0.0f};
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
};

/// As UIVerticalBoxComponent, left to right.
struct UIHorizontalBoxComponent {
  f32 spacing = 0.0f;
};

} // namespace mosaic::ecs

REFLECT_BEGIN(::mosaic::ecs::UIRectComponent)
REFLECT_FIELD(anchor)
REFLECT_FIELD(pivot)
REFLECT_FIELD(offset_px)
REFLECT_FIELD(size_px)
REFLECT_FIELD_AS(color, Color)
REFLECT_FIELD_META(texture_path, .asset = "texture")
REFLECT_FIELD(fill)
REFLECT_FIELD(layer)
REFLECT_FIELD(style_class)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::TextComponent)
REFLECT_FIELD(text)
REFLECT_FIELD_META(font_path, .asset = "font")
REFLECT_FIELD_AS(color, Color)
REFLECT_FIELD(font_size)
REFLECT_FIELD(position)
REFLECT_FIELD(anchor)
REFLECT_FIELD(pivot)
REFLECT_FIELD(layer)
REFLECT_FIELD(outline)
REFLECT_FIELD_AS(outline_color, Color)
REFLECT_FIELD(desired_size_px)
REFLECT_FIELD(style_class)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::ButtonComponent)
REFLECT_FIELD(text)
REFLECT_FIELD_META(font_path, .asset = "font")
REFLECT_FIELD(font_size)
REFLECT_FIELD_AS(normal_color, Color)
REFLECT_FIELD_AS(hover_color, Color)
REFLECT_FIELD_AS(press_color, Color)
REFLECT_FIELD(position)
REFLECT_FIELD(size_px)
REFLECT_FIELD(anchor)
REFLECT_FIELD(pivot)
REFLECT_FIELD(layer)
REFLECT_FIELD(style_class)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::PanelComponent)
REFLECT_FIELD(position)
REFLECT_FIELD(size_px)
REFLECT_FIELD(anchor)
REFLECT_FIELD(pivot)
REFLECT_FIELD_AS(bg_color, Color)
REFLECT_FIELD_META(texture_path, .asset = "texture")
REFLECT_FIELD(border)
REFLECT_FIELD_AS(border_color, Color)
REFLECT_FIELD(nine_slice)
REFLECT_FIELD(layer)
REFLECT_FIELD(style_class)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::UINodeComponent)
REFLECT_FIELD(parent)
REFLECT_FIELD(first_child)
REFLECT_FIELD(next_sibling)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::UISlotComponent)
REFLECT_FIELD(padding)
REFLECT_FIELD(h_align)
REFLECT_FIELD(v_align)
REFLECT_FIELD(fill_h)
REFLECT_FIELD(fill_v)
REFLECT_FIELD(local_offset)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::UILayoutBoxComponent)
REFLECT_FIELD(desired_size)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::UICanvasComponent)
REFLECT_FIELD(explicit_size)
REFLECT_FIELD(anchor)
REFLECT_FIELD(pivot)
REFLECT_FIELD(offset_px)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::UIVerticalBoxComponent)
REFLECT_FIELD(spacing)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::UIHorizontalBoxComponent)
REFLECT_FIELD(spacing)
REFLECT_END()
