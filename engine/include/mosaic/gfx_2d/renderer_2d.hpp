#pragma once

#include <functional>
#include <optional>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/components.hpp>
#include <mosaic/gfx/hud_renderer.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/ui/layout.hpp>

namespace mosaic::gfx_2d {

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
  /// Samples every texture. Renderer2DPass replaces 0 by a bilinear sampler of its own;
  /// SubmitScene2D draws textures as plain white with it.
  u32 default_sampler_slot = 0u;
  /// Font for text whose font_path is empty or unresolved; null selects the built-in bitmap font.
  const gfx::HudFontAtlas *font_atlas = nullptr;
  /// Optional paged Unicode R8 font atlas used when set (preferred over font_atlas/bitmap when
  /// no per-widget HudFontAtlas resolves). Must outlive the draw; pair with
  /// Renderer2DInput::font_uploader so newly rasterized glyphs flush to the GPU automatically.
  gfx::FontAtlas *unicode_font = nullptr;
  /// DPI scale factor passed to unicode_font text layout (default 1.0).
  f32 dpi_scale = 1.0f;
  /// Applies to tilemaps, particles and sprites with screen_space = false. Without it world space
  /// and screen space coincide. UI widgets are always in screen space.
  std::optional<Camera2D> camera{};
  /// Consulted for a component whose tex_slot is unset and texture_path is valid.
  std::function<Texture2DRef(const assets::AssetRef &)> resolve_texture{};
  /// Consulted for a valid font_path. The atlas must be uploaded and outlive the draw.
  std::function<const gfx::HudFontAtlas *(const assets::AssetRef &)> resolve_font{};
  /// Consulted first for a valid font_path. Whoever draws copies new glyphs to the GPU.
  std::function<gfx::FontAtlas *(const assets::AssetRef &)> resolve_unicode_font{};
};

/// Advances SpriteAnimationComponent playback by dt seconds and updates SpriteComponent UVs
/// (including flip_x, flip_y, and loop/clamp behavior). dt = 0 only refreshes the UVs; negative dt
/// does nothing.
MOSAIC_GFX_2D_API void StepSpriteAnimations(ecs::World &world, f32 dt);

/// Spawns, integrates and expires ParticleEmitterComponent particles over dt seconds.
MOSAIC_GFX_2D_API void StepParticles2D(ecs::World &world, f32 dt);

/// Collects 2D scene and UI components (including retained UICheckboxComponent, UISliderComponent,
/// UITextInputComponent with IME composition underline and focus caret, and ancestor
/// UIScrollBoxComponent scissor clipping) from world, sorts deterministically by layer (particles
/// are on layer 0) and appends draw primitives to hud. Sprites and tilemaps take TransformComponent
/// scale and Z rotation about their center (rotation is clockwise on screen). A tilemap starts at
/// world_offset * pixels_per_unit, and only its tiles near the viewport are drawn (all of them
/// while viewport_px is zero). Returns the number of submitted component items.
MOSAIC_GFX_2D_API u32 SubmitScene2D(const ecs::World &world, gfx::HudRenderer &hud,
                                    const Scene2DDesc &desc);

} // namespace mosaic::gfx_2d
