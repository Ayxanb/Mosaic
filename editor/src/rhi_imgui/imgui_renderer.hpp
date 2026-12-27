#pragma once

#include <memory>
#include <span>
#include <vector>

#include <imgui.h>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx {
class ShaderHotReloader;
} // namespace mosaic::gfx

namespace mosaic::editor {

/// Draw with this id to fill a shape with the blurred content below it, sampled at the pixel's own
/// screen position; texture coordinates are ignored and the vertex color tints as usual. Every
/// other ImTextureID is a slot of the SampledImage bindless table.
inline constexpr ImTextureID kBackdropTexture = static_cast<ImTextureID>(~0ull);

/// Which part of the draw data a pass draws. The split is the first command that uses
/// kBackdropTexture.
enum class UiLayer : u8 { All, BelowGlass, FromGlass };

/// A contiguous range of ImGui draw commands that can share a single blurred backdrop.
struct GlassSlice {
  u32 first_cmd = 0u;
  u32 end_cmd = 0u;
  bool uses_backdrop = false;
};

struct ImGuiDrawInput {
  /// From ImGui::GetDrawData(). Must stay unchanged until EndFrame returns.
  const ImDrawData *draw_data = nullptr;
  gfx::GraphHandle target{};
  UiLayer layer = UiLayer::All;
  /// Graph textures the commands sample; the pass declares a read of each.
  std::span<const gfx::GraphHandle> sampled{};
  /// What kBackdropTexture samples. Required when the drawn layer uses it.
  gfx::GraphHandle backdrop{};
  /// Optional command range [cmd_begin, cmd_end) across all CmdLists. When cmd_end > 0, overrides
  /// `layer` so overlapping glass overlays can composite in separate blur passes.
  u32 cmd_begin = 0u;
  u32 cmd_end = 0u;
  /// Layer index used to give each glass pass a unique FrameGraph pass name.
  u32 pass_index = 0u;
};

/// Draws ImGui draw data on mosaic::rhi. Shapes are blended in sRGB encoding and written with
/// premultiplied alpha, over what the target holds. Handles ImTextureData requests of the ImGui
/// context (ImGuiBackendFlags_RendererHasTextures), so fonts of any size appear on demand.
/// Use from the main thread. The device must outlive it.
class ImGuiRenderer {
public:
  ImGuiRenderer() noexcept;
  ImGuiRenderer(ImGuiRenderer &&) noexcept;
  ImGuiRenderer &operator=(ImGuiRenderer &&) noexcept;
  ~ImGuiRenderer();

  /// Loads shaders/imgui_ui.*.spv from `assets` and registers with the current ImGui context.
  /// Targets passed later must have `target_format`.
  [[nodiscard]] static Result<ImGuiRenderer> Create(rhi::RhiDevice &device, const Assets &assets,
                                                    rhi::Format target_format);
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return impl_ != nullptr; }

  /// Rebuilds the pipeline when the shader reloads.
  void AttachHotReload(gfx::ShaderHotReloader &reloader);

  /// Uploads the frame's vertices, indices and changed textures. Call once per frame after
  /// ImGui::Render and before AddToGraph. Fails the frame on an upload error.
  void Prepare(gfx::FrameBuilder &frame, const ImDrawData &draw_data);
  /// Adds one pass drawing input.layer onto input.target. A frame may hold several, each with
  /// another layer.
  void AddToGraph(gfx::FrameBuilder &frame, const ImGuiDrawInput &input);

  /// Whether any command uses kBackdropTexture.
  [[nodiscard]] static bool UsesBackdrop(const ImDrawData &draw_data) noexcept;
  /// Splits draw_data into command slices so overlapping glass surfaces each blur what lies
  /// beneath them (capped to keep blur pass count bounded).
  [[nodiscard]] static std::vector<GlassSlice> PlanGlassLayers(const ImDrawData &draw_data);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::editor
