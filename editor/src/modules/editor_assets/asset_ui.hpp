#pragma once

#include <array>
#include <cmath>
#include <format>
#include <string>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

#include "modules/editor_core/asset_drag.hpp"

namespace mosaic::editor {

/// `value` pixels at scale 1.
[[nodiscard]] inline f32 Px(f32 value) noexcept {
  return std::round(value * ImGui::GetStyle().FontScaleMain);
}

[[nodiscard]] constexpr const char *KindIcon(AssetKind kind) noexcept {
  constexpr std::array<const char *, kAssetKindCount> kIcons{
      ICON_LC_BOX,         ICON_LC_IMAGE,    ICON_LC_CLAPPERBOARD, ICON_LC_PACKAGE,
      ICON_LC_FILE_CODE,   ICON_LC_VOLUME_2, ICON_LC_PALETTE,      ICON_LC_WORKFLOW,
      ICON_LC_FILE_CODE_2, ICON_LC_FILE};
  return kIcons[static_cast<size_t>(kind)];
}

[[nodiscard]] inline std::string FormatBytes(u64 bytes) {
  if (bytes < 1024u) {
    return std::format("{} B", bytes);
  }
  const f64 kilobytes = static_cast<f64>(bytes) / 1024.0;
  return kilobytes < 1024.0 ? std::format("{:.1f} KB", kilobytes)
                            : std::format("{:.1f} MB", kilobytes / 1024.0);
}

/// Starts rendering over the whole of a target of this size with `pipeline` bound.
[[nodiscard]] inline Result<rhi::RenderScope> BeginFullscreen(gfx::RenderPassCtx &ctx,
                                                              gfx::GraphHandle target, u32 width,
                                                              u32 height,
                                                              rhi::PipelineHandle pipeline) {
  const std::array<rhi::RenderingAttachment, 1> colors{
      rhi::RenderingAttachment{.texture = ctx.Texture(target), .load = rhi::LoadOp::CLEAR}};
  MOSAIC_TRY_ASSIGN(
      rhi::RenderScope scope,
      rhi::RenderScope::Begin(ctx.encoder, {.width = width, .height = height, .colors = colors}));
  MOSAIC_TRY(
      ctx.encoder.SetViewport({.w = static_cast<f32>(width), .h = static_cast<f32>(height)}));
  MOSAIC_TRY(ctx.encoder.SetScissor({0, 0, width, height}));
  MOSAIC_TRY(ctx.encoder.BindPipeline(pipeline));
  return scope;
}

} // namespace mosaic::editor
