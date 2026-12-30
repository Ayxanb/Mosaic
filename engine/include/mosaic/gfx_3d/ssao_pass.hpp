#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <cstddef>
#include <string_view>

namespace mosaic {
class Assets;
}
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx_3d {

/// Per-frame settings of SsaoPass.
struct SsaoSettings {
  /// Sampling radius in view-space units.
  f32 radius = 0.65f;
  /// Cosine of the horizon angle ignored to avoid self-occlusion, in [0, 1].
  f32 bias = 0.025f;
  /// intensity scales the occlusion, power is the contrast exponent applied afterwards.
  f32 intensity = 1.15f;
  f32 power = 1.35f;
  /// Depth tolerance of the edge-preserving blur, in Reverse-Z depth units scaled by the center
  /// depth.
  f32 depth_sigma = 0.002f;
  bool half_res = true;
  /// False makes AddToGraph add nothing.
  bool enabled = true;
  bool record_timestamps = true;
};

/// Creation descriptor for SsaoPass SPIR-V shader paths.
struct SsaoDesc {
  std::string_view ssao_vert_path = "assets/shaders/ssao.vertex";
  std::string_view ssao_frag_path = "assets/shaders/ssao.fragment";
  std::string_view blur_vert_path = "assets/shaders/ssao_blur.vertex";
  std::string_view blur_frag_path = "assets/shaders/ssao_blur.fragment";
};

/// Push constants of ssao.slang (112 bytes).
struct alignas(16) SsaoPush {
  glm::mat4 inv_proj{1.0f};
  /// x: proj[0][0], y: proj[1][1], z and w unused.
  glm::vec4 proj_params{1.0f, 1.0f, 0.0f, 0.0f};
  /// x: radius, y: bias, z: intensity, w: power.
  glm::vec4 ao_params{0.65f, 0.025f, 1.15f, 1.35f};
  glm::vec2 inv_resolution{0.0f, 0.0f};
  u32 depth_tex_slot = 0u;
  u32 sampler_slot = 0u;
};
static_assert(sizeof(SsaoPush) == 112u, "SsaoPush must match 112-byte ssao.slang push layout.");
static_assert(sizeof(SsaoPush) <= rhi::MaxPushConstants,
              "SsaoPush exceeds RHI push constant limit.");
static_assert(offsetof(SsaoPush, inv_proj) == 0u, "SsaoPush::inv_proj offset mismatch.");
static_assert(offsetof(SsaoPush, proj_params) == 64u, "SsaoPush::proj_params offset mismatch.");
static_assert(offsetof(SsaoPush, ao_params) == 80u, "SsaoPush::ao_params offset mismatch.");
static_assert(offsetof(SsaoPush, inv_resolution) == 96u,
              "SsaoPush::inv_resolution offset mismatch.");
static_assert(offsetof(SsaoPush, depth_tex_slot) == 104u,
              "SsaoPush::depth_tex_slot offset mismatch.");
static_assert(offsetof(SsaoPush, sampler_slot) == 108u, "SsaoPush::sampler_slot offset mismatch.");

/// Push constants of ssao_blur.slang (32 bytes).
struct alignas(16) SsaoBlurPush {
  glm::vec2 inv_resolution{0.0f, 0.0f};
  f32 depth_sigma = 0.002f;
  f32 pad = 0.0f;
  u32 raw_ao_slot = 0u;
  u32 depth_tex_slot = 0u;
  u32 sampler_slot = 0u;
  /// 0: horizontal, 1: vertical.
  u32 blur_direction = 0u;
};
static_assert(sizeof(SsaoBlurPush) == 32u,
              "SsaoBlurPush must match 32-byte ssao_blur.slang push layout.");
static_assert(sizeof(SsaoBlurPush) <= rhi::MaxPushConstants,
              "SsaoBlurPush exceeds RHI push constant limit.");
static_assert(offsetof(SsaoBlurPush, inv_resolution) == 0u,
              "SsaoBlurPush::inv_resolution offset mismatch.");
static_assert(offsetof(SsaoBlurPush, depth_sigma) == 8u,
              "SsaoBlurPush::depth_sigma offset mismatch.");
static_assert(offsetof(SsaoBlurPush, pad) == 12u, "SsaoBlurPush::pad offset mismatch.");
static_assert(offsetof(SsaoBlurPush, raw_ao_slot) == 16u,
              "SsaoBlurPush::raw_ao_slot offset mismatch.");
static_assert(offsetof(SsaoBlurPush, depth_tex_slot) == 20u,
              "SsaoBlurPush::depth_tex_slot offset mismatch.");
static_assert(offsetof(SsaoBlurPush, sampler_slot) == 24u,
              "SsaoBlurPush::sampler_slot offset mismatch.");
static_assert(offsetof(SsaoBlurPush, blur_direction) == 28u,
              "SsaoBlurPush::blur_direction offset mismatch.");

/// CPU mirror of ssao.slang: view-space position (right-handed, -Z forward) from a top-left-origin
/// UV, Reverse-Z depth and the inverse projection. Returns zero for a degenerate result.
[[nodiscard]] MOSAIC_GFX_3D_API glm::vec3
ReconstructViewPosReverseZ(glm::vec2 uv, f32 depth, const glm::mat4 &inv_proj) noexcept;

/// Per-frame inputs of SsaoPass.
struct SsaoInput {
  /// Single-sampled Reverse-Z D32_FLOAT scene depth.
  gfx::GraphHandle depth{};
  /// Perspective projection.
  glm::mat4 proj{1.0f};
  SsaoSettings settings{};
  std::string_view pass_name = "SsaoPass";
  std::string_view after_pass{};
};

/// Screen-space ambient occlusion from the depth buffer: hemisphere sampling into an R8_UNORM
/// target (1 is unoccluded), then a two-pass depth-aware blur. The device must outlive the pass,
/// and the pass must not be moved or destroyed between AddToGraph and EndFrame.
class MOSAIC_GFX_3D_API SsaoPass {
public:
  static constexpr rhi::Format kAoFormat = rhi::Format::R8_UNORM;
  static constexpr u32 kBlurDirHorizontal = 0u;
  static constexpr u32 kBlurDirVertical = 1u;
  static constexpr u32 kBlurDirUpsample = 2u;

  SsaoPass() = default;
  SsaoPass(const SsaoPass &) = delete;
  SsaoPass &operator=(const SsaoPass &) = delete;
  SsaoPass(SsaoPass &&other) noexcept;
  SsaoPass &operator=(SsaoPass &&other) noexcept;
  ~SsaoPass() noexcept;

  [[nodiscard]] static Result<SsaoPass> Create(rhi::RhiDevice &device, const Assets &assets,
                                               const SsaoDesc &desc = {});

  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Caller-owned pipeline taking SsaoPush; an empty handle restores the built-in one.
  void SetCustomSsaoPipeline(rhi::PipelineHandle custom_pipeline) noexcept;

  /// Caller-owned pipeline taking SsaoBlurPush; an empty handle restores the built-in one.
  void SetCustomBlurPipeline(rhi::PipelineHandle custom_pipeline) noexcept;

  /// Call once per frame. Evaluates and blurs occlusion into a frame-sized (or half-sized) target
  /// and returns it; passes that declare a read get it in their layout. Returns an invalid handle
  /// on a skipped frame, without depth or when settings.enabled is false; if targets cannot be
  /// created the frame is failed.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const SsaoInput &input);

  [[nodiscard]] rhi::TextureHandle OutputTexture() const noexcept {
    return upsampled_ao_ ? upsampled_ao_ : blurred_ao_;
  }
  /// AoTextureSlot and OutputBindlessSlot both return the bindless slot of the output.
  [[nodiscard]] u32 AoTextureSlot() const noexcept {
    return upsampled_ao_ ? upsampled_ao_slot_ : blurred_ao_slot_;
  }
  [[nodiscard]] u32 OutputBindlessSlot() const noexcept {
    return upsampled_ao_ ? upsampled_ao_slot_ : blurred_ao_slot_;
  }
  /// Bindless slot of a linear clamp sampler for reading the output in lighting passes.
  [[nodiscard]] u32 SamplerSlot() const noexcept { return linear_sampler_slot_; }
  [[nodiscard]] u32 Width() const noexcept { return width_; }
  [[nodiscard]] u32 Height() const noexcept { return height_; }
  [[nodiscard]] rhi::PipelineHandle SsaoPipeline() const noexcept {
    return custom_ssao_pipeline_ ? custom_ssao_pipeline_ : ssao_pipeline_;
  }
  [[nodiscard]] rhi::PipelineHandle BlurPipeline() const noexcept {
    return custom_blur_pipeline_ ? custom_blur_pipeline_ : blur_pipeline_;
  }

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets, const SsaoDesc &desc);
  void Release(rhi::RhiDevice &device) noexcept;
  [[nodiscard]] VoidResult EnsureSize(rhi::RhiDevice &device, u32 width, u32 height, bool half_res);
  [[nodiscard]] VoidResult Record(rhi::CommandEncoder &enc, rhi::TextureHandle depth_tex,
                                  u32 depth_bindless_slot, const glm::mat4 &proj,
                                  const SsaoSettings &settings) const;
  void DestroyTargets(rhi::RhiDevice &device) noexcept;

  rhi::RhiDevice *device_ = nullptr;
  rhi::ShaderHandle ssao_vs_{};
  rhi::ShaderHandle ssao_fs_{};
  rhi::ShaderHandle blur_vs_{};
  rhi::ShaderHandle blur_fs_{};

  rhi::PipelineHandle ssao_pipeline_{};
  rhi::PipelineHandle blur_pipeline_{};
  rhi::PipelineHandle custom_ssao_pipeline_{};
  rhi::PipelineHandle custom_blur_pipeline_{};

  rhi::SamplerHandle point_sampler_{};
  u32 point_sampler_slot_ = 0u;
  rhi::SamplerHandle linear_sampler_{};
  u32 linear_sampler_slot_ = 0u;

  // 2-target ping-pong AO buffers:
  // Pass 1 (SSAO) writes blurred_ao_, Pass 2 (H-blur) writes raw_ao_,
  // Pass 3 (V-blur) writes final output back into blurred_ao_.
  rhi::TextureHandle raw_ao_{};
  u32 raw_ao_slot_ = 0u;

  rhi::TextureHandle blurred_ao_{};
  u32 blurred_ao_slot_ = 0u;

  rhi::TextureHandle upsampled_ao_{};
  u32 upsampled_ao_slot_ = 0u;

  u32 width_ = 0u;
  u32 height_ = 0u;
  u32 full_width_ = 0u;
  u32 full_height_ = 0u;
};

} // namespace mosaic::gfx_3d
