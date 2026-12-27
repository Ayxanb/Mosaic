#pragma once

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
