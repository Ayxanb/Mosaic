#pragma once

#include <array>
#include <functional>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/renderer_2d.hpp>
#include <mosaic/gfx/hud_renderer.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx_2d {

class Scene2DAssets;

/// Creation descriptor for Renderer2DPass; see HudDesc.
struct Renderer2DPassDesc {
  rhi::Format target_format = rhi::Format::B8G8R8A8_UNORM_SRGB;
  bool encode_srgb = false;
};

/// Per-frame inputs of Renderer2DPass. scene is copied, but what its callbacks and font_atlas refer
/// to must stay alive until EndFrame returns.
struct Renderer2DInput {
  gfx::GraphHandle target{};
  const ecs::World *world = nullptr; ///< Read when the graph executes.
  std::string_view pass_name = "Renderer2D";
  std::string_view after_pass{};
  bool clear_target = true;
  std::array<f32, 4> clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
  /// A zero viewport_px takes the frame size.
  Scene2DDesc scene{};
  /// Optional StagingUploader paired with scene.unicode_font; flushes dirty atlas glyphs before
  /// BeginRendering so newly rasterized characters appear on the same frame.
  gfx::StagingUploader *font_uploader = nullptr;
  /// Finds the textures and fonts that components name, in place of the callbacks of scene, and
  /// gives the sampler if scene has none.
  Scene2DAssets *assets = nullptr;
  /// Runs during EndFrame after the world is submitted, to add primitives.
  std::function<void(gfx::HudRenderer &)> overlay_hook{};
};

/// Self-contained FrameGraph 2D/UI pass driving SubmitScene2D + HudRenderer in either standalone 2D
/// (clear_target = true) or UI overlay (clear_target = false) mode with zero 3D/PBR dependencies.
class MOSAIC_GFX_2D_API Renderer2DPass {
public:
  Renderer2DPass() = default;
  Renderer2DPass(const Renderer2DPass &) = delete;
  Renderer2DPass &operator=(const Renderer2DPass &) = delete;
  Renderer2DPass(Renderer2DPass &&other) noexcept;
  Renderer2DPass &operator=(Renderer2DPass &&other) noexcept;
  ~Renderer2DPass() noexcept { Destroy(); }

  [[nodiscard]] static Result<Renderer2DPass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                     const Renderer2DPassDesc &desc = {});
  /// Releases the GPU resources; the device must still be alive.
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return hud_.IsValid(); }

  [[nodiscard]] gfx::HudRenderer &Hud() noexcept { return hud_; }
  [[nodiscard]] const gfx::HudRenderer &Hud() const noexcept { return hud_; }
  [[nodiscard]] u32 LastSubmittedItems() const noexcept { return last_submitted_items_; }

  /// Draws the world's 2D items (and the overlay hook) into input.target and returns it; returns an
  /// invalid handle and adds nothing for a skipped frame, an invalid pass or target, or a null
  /// world. The pass and this object must stay unmoved until EndFrame returns.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const Renderer2DInput &input);

private:
  rhi::RhiDevice *device_ = nullptr;
  gfx::HudRenderer hud_{};
  /// Bilinear, clamped; used when Scene2DDesc::default_sampler_slot is 0.
  gfx::MovableHandle<rhi::SamplerHandle> fallback_sampler_{};
  u32 fallback_sampler_slot_ = 0u;
  u32 last_submitted_items_ = 0u;
};

} // namespace mosaic::gfx_2d
