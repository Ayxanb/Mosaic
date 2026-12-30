#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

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

enum class Particle3DBlendMode : u8 {
  Alpha = 0u,
  Additive = 1u,
};

/// 48-byte GPU payload for one camera-facing billboard particle (16-byte aligned).
struct alignas(16) GpuParticle3D {
  glm::vec4 pos_size{0.0f, 0.0f, 0.0f, 1.0f}; /// 0..15: xyz = world pos, w = quad width/height.
  glm::vec4 color{1.0f};                      /// 16..31: linear RGBA color.
  /// 32..47: x = rotation radians (bit-cast f32), y = soft_depth_range (bit-cast f32),
  /// z = texture_bindless (0 = radial soft disc), w = flags.
  glm::uvec4 meta{0u};
};
static_assert(sizeof(GpuParticle3D) == 48u, "GpuParticle3D must remain 48 bytes.");
static_assert(alignof(GpuParticle3D) == 16u, "GpuParticle3D must be 16-byte aligned.");
static_assert(offsetof(GpuParticle3D, pos_size) == 0u);
static_assert(offsetof(GpuParticle3D, color) == 16u);
static_assert(offsetof(GpuParticle3D, meta) == 32u);

/// Target formats of Particle3DPass, which its pipelines are built for.
struct Particle3DDesc {
  rhi::Format color_format = rhi::Format::R16G16B16A16_FLOAT;
  rhi::Format depth_format = rhi::Format::D32_FLOAT;
};

/// Per-frame inputs of Particle3DPass.
struct Particle3DInput {
  gfx::GraphHandle color_target{};
  /// Optional Reverse-Z D32_FLOAT snapshot for soft depth fade; invalid disables soft fade.
  gfx::GraphHandle depth_snapshot{};
  /// Optional scene depth for depth testing against opaque geometry (read-only).
  gfx::GraphHandle depth_target{};
  rhi::BoundBuffer frame_ubo{};
  u32 default_sampler_slot = 0u;
  Particle3DBlendMode blend_mode = Particle3DBlendMode::Alpha;
  std::span<const GpuParticle3D> particles{};
  std::string_view pass_name = "Particle3DPass";
  std::string_view after_pass{};
};

/// Opt-in 3D billboard particle pass. Generates 6 vertices per particle via SV_VertexID, zero
/// VB/IB needed, with soft depth fade against Reverse-Z depth_snapshot.
class MOSAIC_GFX_3D_API Particle3DPass {
public:
  static constexpr u32 kFramesInFlight = 3u;
  static constexpr u32 kInitialCapacity = 256u;

  Particle3DPass() = default;
  Particle3DPass(const Particle3DPass &) = delete;
  Particle3DPass &operator=(const Particle3DPass &) = delete;
  Particle3DPass(Particle3DPass &&other) noexcept;
  Particle3DPass &operator=(Particle3DPass &&other) noexcept;
  ~Particle3DPass() noexcept;

  [[nodiscard]] static Result<Particle3DPass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                     const Particle3DDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Returns color_target unchanged (and adds no pass) when particles is empty or frame is skipped.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const Particle3DInput &input);

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                rhi::Format color_format, rhi::Format depth_format);
  [[nodiscard]] VoidResult EnsureCapacity(rhi::RhiDevice &device, u32 required_count);
  [[nodiscard]] VoidResult EnsurePipelines(rhi::RhiDevice &device, rhi::Format color_format,
                                           rhi::Format depth_format);
  void Release(rhi::RhiDevice &device) noexcept;

  rhi::RhiDevice *device_ = nullptr;
  gfx::MovableHandle<rhi::ShaderHandle> vs_{};
  gfx::MovableHandle<rhi::ShaderHandle> fs_{};
  gfx::MovableHandle<rhi::PipelineHandle> alpha_pipeline_{};
  gfx::MovableHandle<rhi::PipelineHandle> additive_pipeline_{};
  gfx::MovableHandle<rhi::SamplerHandle> fallback_sampler_{};
  u32 fallback_sampler_slot_ = 0u;
  rhi::Format color_format_ = rhi::Format::UNKNOWN;
  rhi::Format depth_format_ = rhi::Format::UNKNOWN;
  gfx::UploadStorageRing<GpuParticle3D, kFramesInFlight> particle_ring_{};
  std::vector<GpuParticle3D> scratch_{};
};

} // namespace mosaic::gfx_3d
