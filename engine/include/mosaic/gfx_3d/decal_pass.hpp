#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx_3d {

/// 112-byte GPU payload for one oriented box decal (16-byte aligned).
struct alignas(16) GpuDecalData {
  glm::mat4 inv_model{1.0f};   /// 0..63: world to decal local space (unit cube [-0.5, 0.5]^3).
  glm::vec4 albedo_tint{1.0f}; /// 64..79: linear RGBA tint; a multiplies texture alpha.
  /// 80..95: x = albedo_bindless (0 = solid tint), y = normal_bindless, z = sampler_bindless,
  /// w = flags.
  glm::uvec4 tex_slots{0u};
  /// 96..111: x = roughness, y = metallic, z = edge_fade [0, 0.5], w = opacity [0, 1].
  glm::vec4 params{0.5f, 0.0f, 0.1f, 1.0f};
};
static_assert(sizeof(GpuDecalData) == 112u, "GpuDecalData must remain 112 bytes.");
static_assert(alignof(GpuDecalData) == 16u, "GpuDecalData must be 16-byte aligned.");
static_assert(offsetof(GpuDecalData, inv_model) == 0u);
static_assert(offsetof(GpuDecalData, albedo_tint) == 64u);
static_assert(offsetof(GpuDecalData, tex_slots) == 80u);
static_assert(offsetof(GpuDecalData, params) == 96u);

/// Target formats of DecalPass, which its pipelines are built for.
struct DecalDesc {
  rhi::Format color_format = rhi::Format::R16G16B16A16_FLOAT;
};

/// Per-frame inputs of DecalPass.
struct DecalInput {
  gfx::GraphHandle color_target{};
  /// Single-sampled Reverse-Z D32_FLOAT snapshot readable in fragment shader.
  gfx::GraphHandle depth_snapshot{};
  rhi::BoundBuffer frame_ubo{};
  u32 default_sampler_slot = 0u;
  std::span<const GpuDecalData> decals{};
  std::string_view pass_name = "DecalPass";
  std::string_view after_pass{};
};

/// Opt-in screen-space deferred box decal pass. Allocates zero SSBO memory until non-empty decals
/// are submitted; skips AddToGraph with zero cost when decals is empty.
class MOSAIC_GFX_3D_API DecalPass {
public:
  static constexpr u32 kFramesInFlight = 3u;
  static constexpr u32 kInitialCapacity = 64u;

  DecalPass() = default;
  DecalPass(const DecalPass &) = delete;
  DecalPass &operator=(const DecalPass &) = delete;
  DecalPass(DecalPass &&other) noexcept;
  DecalPass &operator=(DecalPass &&other) noexcept;
  ~DecalPass() noexcept;

  [[nodiscard]] static Result<DecalPass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                const DecalDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Returns color_target unchanged (and adds no pass) when decals is empty or frame is skipped.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const DecalInput &input);

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                rhi::Format color_format);
  [[nodiscard]] VoidResult EnsureCapacity(rhi::RhiDevice &device, u32 required_count);
  [[nodiscard]] VoidResult EnsurePipeline(rhi::RhiDevice &device, rhi::Format color_format);
  void Release(rhi::RhiDevice &device) noexcept;

  rhi::RhiDevice *device_ = nullptr;
  gfx::MovableHandle<rhi::ShaderHandle> vs_{};
  gfx::MovableHandle<rhi::ShaderHandle> fs_{};
  gfx::MovableHandle<rhi::PipelineHandle> pipeline_{};
  gfx::MovableHandle<rhi::SamplerHandle> fallback_sampler_{};
  u32 fallback_sampler_slot_ = 0u;
  rhi::Format color_format_ = rhi::Format::UNKNOWN;
  gfx::UploadStorageRing<GpuDecalData, kFramesInFlight> decal_ring_{};
  std::vector<GpuDecalData> scratch_{};
};

} // namespace mosaic::gfx_3d
