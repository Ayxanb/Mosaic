#pragma once

#include <string>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/core/curve.hpp>
#include <mosaic/ecs/asset_guid.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/types.hpp>

namespace mosaic::ecs {

/// A textured rectangle. Its top left corner is TransformComponent x/y; size is in pixels and layer
/// sorts ascending.
struct SpriteComponent {
  assets::AssetRef texture_path;
  glm::vec4 color = {1.0f, 1.0f, 1.0f, 1.0f};
  glm::vec2 size = {64.0f, 64.0f};
  glm::vec2 uv_min = {0.0f, 0.0f};
  glm::vec2 uv_max = {1.0f, 1.0f};
  bool screen_space = true; ///< Ignores the camera.
  i32 layer = 0;
  rhi::BindlessSlot tex_slot; ///< Overrides texture_path when set.
};

/// Flipbook over a columns x rows atlas, frames numbered row by row. Playback covers [start_frame,
/// end_frame], end_frame < 0 meaning the last frame; timer is in seconds. A non-looping animation
/// stops on end_frame and clears playing.
struct SpriteAnimationComponent {
  i32 frame_count = 1;
  i32 columns = 1;
  i32 rows = 1;
  f32 fps = 12.0f;
  i32 start_frame = 0;
  i32 end_frame = -1;
  i32 current_frame = 0;
  f32 timer = 0.0f;
  bool playing = true;
  bool loop = true;
  bool flip_x = false;
  bool flip_y = false;
};

/// Screen-space widget rectangle. anchor is a fraction of the parent (or viewport), pivot a
/// fraction of this rect, offset_px and size_px are pixels. fill in [0, 1] crops from the right,
/// clip_to scissors to another widget's rect.
struct UIRectComponent {
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  glm::vec2 offset_px = {0.0f, 0.0f};
  glm::vec2 size_px = {200.0f, 24.0f};
  glm::vec4 color = {1.0f, 1.0f, 1.0f, 1.0f};
  assets::AssetRef texture_path;
  f32 fill = 1.0f;
  i32 layer = 0;
  rhi::BindlessSlot tex_slot;
  ecs::Entity clip_to = ecs::InvalidEntity;
};

/// Screen-space text placed like UIRectComponent, or at its UILayoutBoxComponent position once
/// arranged. font_size is in pixels.
struct TextComponent {
  std::string text;
  assets::AssetRef font_path;
  glm::vec4 color = {1.0f, 1.0f, 1.0f, 1.0f};
  f32 font_size = 24.0f;
  glm::vec2 position = {100.0f, 100.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  i32 layer = 0;
  f32 outline = 0.0f; ///< Width in pixels of the outline around the text; 0 draws none.
  glm::vec4 outline_color = {0.0f, 0.0f, 0.0f, 0.8f};
  ecs::Entity clip_to = ecs::InvalidEntity;
  glm::vec2 desired_size_px = {0.0f, 0.0f}; ///< Zero measures the text.
};

/// A live particle; age and life are in seconds.
struct Particle {
  glm::vec3 position{0.0f};
  glm::vec3 velocity{0.0f};
  f32 age = 0.0f;
  f32 life = 1.0f;
};

namespace detail {
inline core::Curve DefaultSizeOverLifeCurve() {
  core::Curve c;
  c.AddKey(0.0f, 8.0f, core::CurveInterp::Linear);
  c.AddKey(1.0f, 19.0f, core::CurveInterp::Linear);
  return c;
}
inline core::Curve DefaultAlphaOverLifeCurve() {
  core::Curve c;
  c.AddKey(0.0f, 1.0f, core::CurveInterp::Linear);
  c.AddKey(1.0f, 0.0f, core::CurveInterp::Linear);
  return c;
}
} // namespace detail

/// Point emitter stepped by StepParticles2D. spawn_rate is per second, lifetimes are seconds, and
/// size_over_life and alpha_over_life are evaluated over age / life. 2D drawing uses x and y only:
/// positions, velocities and sizes are pixels with y down.
struct ParticleEmitterComponent {
  f32 spawn_rate = 24.0f;
  f32 lifetime = 2.0f;
  f32 lifetime_variance = 0.3f;
  glm::vec3 velocity = {0.0f, -48.0f, 0.0f};
  f32 velocity_spread = 20.0f;
  glm::vec3 gravity = {0.0f, 32.0f, 0.0f};
  glm::vec3 color = {1.0f, 0.5f, 0.15f};
  core::Curve size_over_life = detail::DefaultSizeOverLifeCurve();
  core::Curve alpha_over_life = detail::DefaultAlphaOverLifeCurve();
  assets::AssetRef texture_path;
  u32 max_particles = 256;
  bool additive = true;
  /// Particles stay where they were spawned instead of following the entity.
  bool world_space = true;
  bool playing = true;

  /// Simulation state.
  std::vector<Particle> particles;
  f32 spawn_accum = 0.0f;
  u32 rng = 0x2545F491u;
  rhi::BindlessSlot tex_slot;
};

/// grid_w x grid_h tiles, row by row. Each value indexes the columns x rows tileset atlas; negative
/// or missing entries are empty. world_offset times pixels_per_unit gives the top left corner in
/// pixels.
struct TilemapComponent {
  assets::AssetRef tileset_path;
  glm::vec2 tile_size_px = {16.0f, 16.0f};
  i32 grid_w = 0, grid_h = 0;
  std::vector<i32> tiles;
  glm::vec2 world_offset = {0.0f, 0.0f};
  f32 pixels_per_unit = 32.0f;
  i32 layer = 0;
  rhi::BindlessSlot tex_slot;
  i32 columns = 1;
  i32 rows = 1;
};

/// Screen-space button placed like UIRectComponent. hovered, pressed and was_down are written by
/// UpdateUILayoutAndButtons; an inactive button is neither drawn nor clickable.
struct ButtonComponent {
  std::string text;
  assets::AssetRef font_path;
  f32 font_size = 20.0f;
  glm::vec4 normal_color = {0.2f, 0.5f, 0.8f, 1.0f};
  glm::vec4 hover_color = {0.3f, 0.6f, 0.9f, 1.0f};
  glm::vec4 press_color = {0.1f, 0.3f, 0.6f, 1.0f};
  glm::vec2 position = {100.0f, 100.0f};
  glm::vec2 size_px = {160.0f, 40.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  i32 layer = 0;
  bool active = true;
  bool hovered = false;
  bool pressed = false;
  bool was_down = false;
};

/// Screen-space background rectangle. nine_slice is the unstretched border in pixels and texels, 0
/// stretching the whole texture; border is an outline width in pixels.
struct PanelComponent {
  glm::vec2 position = {50.0f, 50.0f};
  glm::vec2 size_px = {300.0f, 200.0f};
  glm::vec2 anchor = {0.0f, 0.0f};
  glm::vec2 pivot = {0.0f, 0.0f};
  glm::vec4 bg_color = {0.1f, 0.1f, 0.15f, 0.9f};
  assets::AssetRef texture_path;
  f32 border = 0.0f;
  glm::vec4 border_color = {0.4f, 0.4f, 0.5f, 1.0f};
  f32 nine_slice = 0.0f;
  i32 layer = -10;
  rhi::BindlessSlot tex_slot;
  /// Texel size of tex_slot, which nine-slicing needs; a resolved texture_path supplies its own.
  glm::vec2 tex_size_px = {0.0f, 0.0f};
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

REFLECT_BEGIN(::mosaic::ecs::SpriteComponent)
REFLECT_FIELD_META(texture_path, .asset = "texture")
REFLECT_FIELD_AS(color, Color)
REFLECT_FIELD(size)
REFLECT_FIELD(uv_min)
REFLECT_FIELD(uv_max)
REFLECT_FIELD(screen_space)
REFLECT_FIELD(layer)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::SpriteAnimationComponent)
REFLECT_FIELD(frame_count)
REFLECT_FIELD(columns)
REFLECT_FIELD(rows)
REFLECT_FIELD(fps)
REFLECT_FIELD(start_frame)
REFLECT_FIELD(end_frame)
REFLECT_FIELD(playing)
REFLECT_FIELD(loop)
REFLECT_FIELD(flip_x)
REFLECT_FIELD(flip_y)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::UIRectComponent)
REFLECT_FIELD(anchor)
REFLECT_FIELD(pivot)
REFLECT_FIELD(offset_px)
REFLECT_FIELD(size_px)
REFLECT_FIELD_AS(color, Color)
REFLECT_FIELD_META(texture_path, .asset = "texture")
REFLECT_FIELD(fill)
REFLECT_FIELD(layer)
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
REFLECT_END()

REFLECT_BEGIN(::mosaic::core::Keyframe)
REFLECT_FIELD(time)
REFLECT_FIELD(value)
REFLECT_FIELD(in_tangent)
REFLECT_FIELD(out_tangent)
REFLECT_FIELD(interp)
REFLECT_END()

REFLECT_BEGIN(::mosaic::core::Curve)
REFLECT_FIELD(keys)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::ParticleEmitterComponent)
REFLECT_FIELD(spawn_rate)
REFLECT_FIELD(lifetime)
REFLECT_FIELD(lifetime_variance)
REFLECT_FIELD(velocity)
REFLECT_FIELD(velocity_spread)
REFLECT_FIELD(gravity)
REFLECT_FIELD_AS(color, Color)
REFLECT_FIELD(size_over_life)
REFLECT_FIELD(alpha_over_life)
REFLECT_FIELD_META(texture_path, .asset = "texture")
REFLECT_FIELD(max_particles)
REFLECT_FIELD(additive)
REFLECT_FIELD(world_space)
REFLECT_FIELD(playing)
REFLECT_END()

REFLECT_BEGIN(::mosaic::ecs::TilemapComponent)
REFLECT_FIELD_META(tileset_path, .asset = "texture")
REFLECT_FIELD(tile_size_px)
REFLECT_FIELD(grid_w)
REFLECT_FIELD(grid_h)
REFLECT_FIELD(tiles)
REFLECT_FIELD(world_offset)
REFLECT_FIELD(pixels_per_unit)
REFLECT_FIELD(layer)
REFLECT_FIELD(columns)
REFLECT_FIELD(rows)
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