#pragma once

#include <functional>
#include <optional>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/components.hpp>
#include <mosaic/gfx/hud_renderer.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::gfx_2d {

/// Buttons clicked during one UpdateUILayoutAndButtons call.
struct UIUpdateResult {
  u32 clicked_count = 0u;
  ecs::Entity last_clicked = ecs::InvalidEntity;
};

/// Bindless 2D texture an AssetRef resolved to; slot 0 means unavailable.
struct Texture2DRef {
  u32 slot = 0u;
  u32 width = 0u; ///< Texels.
  u32 height = 0u;
};

/// View onto world space, which is in pixels with y down. center appears at the middle of the
/// viewport.
struct Camera2D {
  glm::vec2 center{0.0f};
  f32 zoom = 1.0f;
};

/// How SubmitScene2D turns a world into quads.
struct Scene2DDesc {
  glm::vec2 viewport_px{0.0f};
  u32 default_sampler_slot = 0u;
  /// Font for text whose font_path is empty or unresolved; null selects the built-in bitmap font.
  const gfx::HudFontAtlas *font_atlas = nullptr;
  /// Applies to tilemaps, particles and sprites with screen_space = false. Without it world space
  /// and screen space coincide. UI widgets are always in screen space.
  std::optional<Camera2D> camera{};
  /// Consulted for a component whose tex_slot is unset and texture_path is valid.
  std::function<Texture2DRef(const assets::AssetRef &)> resolve_texture{};
  /// Consulted for a valid font_path. The atlas must be uploaded and outlive the draw.
  std::function<const gfx::HudFontAtlas *(const assets::AssetRef &)> resolve_font{};
};

/// Advances SpriteAnimationComponent playback by dt seconds and updates SpriteComponent UVs
/// (including flip_x, flip_y, and loop/clamp behavior). dt = 0 only refreshes the UVs; negative dt
/// does nothing.
MOSAIC_GFX_2D_API void StepSpriteAnimations(ecs::World &world, f32 dt);

/// Spawns, integrates and expires ParticleEmitterComponent particles over dt seconds.
MOSAIC_GFX_2D_API void StepParticles2D(ecs::World &world, f32 dt);

/// Computes anchored/pivoted UI rects, lays out UIVerticalBoxComponent and UIHorizontalBoxComponent
/// hierarchies via UINodeComponent, and updates ButtonComponent hover/press/click state from the
/// mouse position in viewport pixels. A click is a release over a button the press started on, so
/// call it once per input frame. Laid-out rects go to UILayoutBoxComponent, which is added to
/// children that lack one.
MOSAIC_GFX_2D_API UIUpdateResult UpdateUILayoutAndButtons(ecs::World &world, glm::vec2 viewport_px,
                                                          glm::vec2 mouse_px, bool mouse_down);

/// Collects 2D scene and UI components from world, sorts deterministically by layer (particles are
/// on layer 0) and appends draw primitives to hud. Sprites and tilemaps take TransformComponent
/// scale and Z rotation about their center (rotation is clockwise on screen). A tilemap starts at
/// world_offset * pixels_per_unit, and only its tiles near the viewport are drawn (all of them
/// while viewport_px is zero). Returns the number of submitted component items.
MOSAIC_GFX_2D_API u32 SubmitScene2D(const ecs::World &world, gfx::HudRenderer &hud,
                                    const Scene2DDesc &desc);

} // namespace mosaic::gfx_2d
