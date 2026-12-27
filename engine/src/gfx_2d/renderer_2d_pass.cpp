#include <mosaic/gfx_2d/renderer_2d_pass.hpp>

#include <array>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_2d/renderer_2d.hpp>

namespace mosaic::gfx_2d {

Result<Renderer2DPass> Renderer2DPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                              const Renderer2DPassDesc &desc) {
  auto hud = gfx::HudRenderer::Create(device, assets, {.output_format = desc.target_format});
  if (!hud) {
    return std::unexpected(hud.error());
  }
  Renderer2DPass pass;
  pass.hud_ = std::move(*hud);
  return pass;
}

void Renderer2DPass::Destroy() noexcept {
  hud_.Destroy();
  last_submitted_items_ = 0u;
}

gfx::GraphHandle Renderer2DPass::AddToGraph(gfx::FrameBuilder &frame,
                                            const Renderer2DInput &input) {
  const gfx::GraphHandle target = input.target;
  if (frame.IsSkipped() || !IsValid() || !target.IsValid() || input.world == nullptr) {
    return {};
  }

  const std::string_view name = input.pass_name.empty() ? "Renderer2D" : input.pass_name;
  gfx::PassBuilder pass = frame.AddPass(name, rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  pass.Write(target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .SideEffect(true)
      .Execute([this, target, world = input.world, clear_target = input.clear_target,
                clear_color = input.clear_color, scene = input.scene,
                font_uploader = input.font_uploader,
                overlay_hook = input.overlay_hook](gfx::RenderPassCtx &ctx) mutable -> VoidResult {
        const rhi::TextureHandle dst_tex = ctx.Texture(target);
        if (!dst_tex) {
          return {};
        }

        const rhi::Format dst_fmt = ctx.TextureFormat(target);
        if (dst_fmt != rhi::Format::UNKNOWN) {
          if (auto r = hud_.SetOutputFormat(ctx.device, dst_fmt); !r) {
            return r;
          }
        }

        hud_.Clear();
        if (scene.viewport_px.x <= 0.0f || scene.viewport_px.y <= 0.0f) {
          scene.viewport_px = {static_cast<f32>(ctx.width), static_cast<f32>(ctx.height)};
        }
        last_submitted_items_ = SubmitScene2D(*world, hud_, scene);
        if (overlay_hook) {
          overlay_hook(hud_);
        }
        if (scene.unicode_font != nullptr && font_uploader != nullptr &&
            scene.unicode_font->HasDirtyRects()) {
          MOSAIC_TRY(scene.unicode_font->FlushToGpu(ctx.device, *font_uploader, ctx.encoder));
        }

        const rhi::RenderingAttachment att{
            .texture = dst_tex,
            .layout = rhi::ImageLayout::ColorAttachment,
            .load = clear_target ? rhi::LoadOp::CLEAR : rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
            .clear_color = clear_color,
        };
        const std::array<rhi::RenderingAttachment, 1> colors = {att};
        if (auto r = ctx.encoder.BeginRendering(
                {.width = ctx.width, .height = ctx.height, .colors = colors});
            !r) {
          return r;
        }

        (void)ctx.encoder.SetViewport(
            {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height), 0.0f, 1.0f});
        (void)ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height});

        const bool drawn = hud_.UploadAndDraw(ctx.device, ctx.encoder, ctx.width, ctx.height);
        MOSAIC_TRY(ctx.encoder.EndRendering());
        return drawn ? VoidResult{}
                     : std::unexpected(Error{ErrorCategory::DeviceFailure,
                                             "Renderer2DPass: recording the draw failed"});
      });
  return target;
}

} /* namespace mosaic::gfx_2d */
