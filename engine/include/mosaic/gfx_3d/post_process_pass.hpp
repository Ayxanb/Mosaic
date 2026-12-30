#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <array>
#include <string_view>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>

namespace mosaic {
class Assets;
}
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx_3d {

/// Filmic tone-mapping operator of tonemap_post.slang.
enum class ToneMapMode : u8 { Aces = 0u, Agx = 1u };
enum class AntiAliasingMode : u8 { None = 0u, Fxaa = 1u, Taa = 2u, Msaa4x = 3u };

/// Per-frame settings of HdrPostProcessPass.
struct HdrPostProcessSettings {
  /// Linear multiplier applied before tone mapping.
  f32 exposure = 1.0f;
  /// Scene-linear brightness, before exposure, above which pixels bloom; bloom_soft_knee softens
  /// the transition.
  f32 bloom_threshold = 1.15f;
  f32 bloom_soft_knee = 0.5f;
  f32 bloom_intensity = 0.08f;
  /// Upsample filter radius in source texels.
  f32 bloom_filter_radius = 1.0f;
  /// 0 disables.
  f32 vignette_strength = 0.12f;
  /// Clamped to [0, 0.25].
  f32 grain_strength = 0.0f;
  ToneMapMode tonemap_mode = ToneMapMode::Aces;
  bool bloom_enabled = true;
  bool record_timestamps = true;

  /// TAA runs before bloom and tonemap, and is skipped without a depth input.
  bool taa_enabled = false;
  bool taa_reset_history = false;
  /// Previous unjittered view_proj * inverse(current unjittered view_proj); used when there is no
  /// velocity input.
  glm::mat4 taa_reproj_matrix{1.0f};
  /// This frame's projection jitter in NDC, as given to ApplyTaaJitter.
  glm::vec2 taa_jitter_current{0.0f, 0.0f};
  /// Weight of the current frame, from static (min) to moving or disoccluded (max) pixels.
  f32 taa_feedback_min = 0.05f;
  f32 taa_feedback_max = 0.25f;
  /// Width of the history clipping box in standard deviations.
  f32 taa_variance_gamma = 1.1f;
  bool fxaa_enabled = false;
  /// Contrast adaptive sharpening, clamped to [0, 1].
  f32 sharpen_strength = 0.0f;
};

/// Shader paths and output format. Empty or unloadable TAA or FXAA paths leave that feature
/// unavailable; the other shaders are required.
struct HdrPostProcessDesc {
  std::string_view bloom_downsample_vert_path = "assets/shaders/bloom_downsample.vertex";
  std::string_view bloom_downsample_frag_path = "assets/shaders/bloom_downsample.fragment";
  std::string_view bloom_upsample_vert_path = "assets/shaders/bloom_upsample.vertex";
  std::string_view bloom_upsample_frag_path = "assets/shaders/bloom_upsample.fragment";
  std::string_view tonemap_vert_path = "assets/shaders/tonemap_post.vertex";
  std::string_view tonemap_frag_path = "assets/shaders/tonemap_post.fragment";
  std::string_view taa_vert_path = "assets/shaders/taa_resolve.vertex";
  std::string_view taa_frag_path = "assets/shaders/taa_resolve.fragment";
  std::string_view fxaa_vert_path = "assets/shaders/fxaa_cas_post.vertex";
  std::string_view fxaa_frag_path = "assets/shaders/fxaa_cas_post.fragment";
  rhi::Format output_format = rhi::Format::B8G8R8A8_UNORM_SRGB;
  /// Clamped to kMaxBloomMips; 0 disables bloom.
  u32 bloom_mip_count = 5u;
};

/// Per-frame inputs of HdrPostProcessPass.
struct HdrPostProcessInput {
  /// Scene-linear color of the frame's size.
  gfx::GraphHandle hdr_color{};
  gfx::GraphHandle destination{};
  /// Required by TAA.
  gfx::GraphHandle depth{};
  /// Optional UV-space motion vectors (current - previous).
  gfx::GraphHandle velocity{};
  HdrPostProcessSettings settings{};
  std::string_view pass_name = "HdrPostProcess";
};

/// Mip-chain bloom, optional TAA and FXAA, and tone mapping from an HDR color target. The device
/// must outlive the pass, and the pass must not be moved or destroyed between AddToGraph and
/// EndFrame.
class MOSAIC_GFX_3D_API HdrPostProcessPass {
public:
  static constexpr rhi::Format kHdrFormat = rhi::Format::R11G11B10_FLOAT;
  static constexpr u32 kMaxBloomMips = 6u;

  HdrPostProcessPass() = default;
  HdrPostProcessPass(const HdrPostProcessPass &) = delete;
  HdrPostProcessPass &operator=(const HdrPostProcessPass &) = delete;
  HdrPostProcessPass(HdrPostProcessPass &&other) noexcept;
  HdrPostProcessPass &operator=(HdrPostProcessPass &&other) noexcept;
  ~HdrPostProcessPass() noexcept;

  [[nodiscard]] static Result<HdrPostProcessPass>
  Create(rhi::RhiDevice &device, const Assets &assets, const HdrPostProcessDesc &desc = {});

  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Caller-owned replacement for the tonemap pipeline, matching the push constants of
  /// tonemap_post.slang and the destination format; FXAA is skipped while it is set. An empty
  /// handle restores the built-in one.
  void SetCustomTonemapPipeline(rhi::PipelineHandle custom_pipeline) noexcept;

  /// Makes the next TAA frame start without history.
  void InvalidateTaaHistory() noexcept { taa_history_valid_ = false; }
  /// Whether the optional TAA / FXAA shaders were available at Create.
  [[nodiscard]] bool HasTaa() const noexcept { return static_cast<bool>(taa_pipeline_); }
  [[nodiscard]] bool HasFxaa() const noexcept {
    return static_cast<bool>(fxaa_pipeline_) && static_cast<bool>(tonemap_ldr_pipeline_);
  }

  /// Call once per frame. Adds TAA resolve, bloom and tonemap/FXAA from hdr_color into destination,
  /// which is left in ColorAttachment layout for UI. Intermediate targets are sized from the frame
  /// and allocated only for the features the settings enable. Returns destination, or an invalid
  /// handle on a skipped frame or missing input; if targets cannot be created the frame is failed.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame,
                                            const HdrPostProcessInput &input);

  [[nodiscard]] u32 Width() const noexcept { return width_; }
  [[nodiscard]] u32 Height() const noexcept { return height_; }
  /// The mipped bloom chain and its level count; empty until a frame enables bloom.
  [[nodiscard]] rhi::TextureHandle BloomTexture() const noexcept { return bloom_; }
  [[nodiscard]] u32 BloomLevels() const noexcept { return bloom_levels_; }
  [[nodiscard]] rhi::PipelineHandle TonemapPipeline() const noexcept {
    return custom_tonemap_pipeline_ ? custom_tonemap_pipeline_ : tonemap_pipeline_;
  }

private:
  struct BloomMip {
    u32 slot = 0u;
    u32 width = 0u;
    u32 height = 0u;
  };

  struct SceneInputs {
    rhi::TextureHandle depth{};
    u32 depth_slot = 0u;
    rhi::TextureHandle velocity{};
    u32 velocity_slot = 0u;
  };

  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                const HdrPostProcessDesc &desc);
  void Release(rhi::RhiDevice &device) noexcept;
  [[nodiscard]] VoidResult EnsureSize(rhi::RhiDevice &device, u32 width, u32 height,
                                      const HdrPostProcessSettings &settings);
  [[nodiscard]] VoidResult SetOutputFormat(rhi::RhiDevice &device, rhi::Format output_format);
  [[nodiscard]] VoidResult Record(rhi::CommandEncoder &enc, rhi::TextureHandle src_hdr,
                                  u32 src_hdr_slot, rhi::TextureHandle dst_target, u32 dst_width,
                                  u32 dst_height, bool dst_is_srgb, const SceneInputs &scene,
                                  const HdrPostProcessSettings &settings);
  void DestroyTargets(rhi::RhiDevice &device) noexcept;

  rhi::RhiDevice *device_ = nullptr;
  rhi::ShaderHandle downsample_vs_{};
  rhi::ShaderHandle downsample_fs_{};
  rhi::ShaderHandle upsample_vs_{};
  rhi::ShaderHandle upsample_fs_{};
  rhi::ShaderHandle tonemap_vs_{};
  rhi::ShaderHandle tonemap_fs_{};

  rhi::PipelineHandle bloom_downsample_pipeline_{};
  rhi::PipelineHandle bloom_upsample_pipeline_{};
  rhi::PipelineHandle tonemap_pipeline_{};
  rhi::PipelineHandle custom_tonemap_pipeline_{};

  rhi::SamplerHandle linear_sampler_{};
  u32 linear_sampler_slot_ = 0u;

  rhi::TextureHandle bloom_{};
  std::array<BloomMip, kMaxBloomMips> bloom_mips_{}; // one sampled view per level
  u32 bloom_levels_ = 0u;
  rhi::Format output_format_ = rhi::Format::UNKNOWN;
  u32 bloom_mip_count_ = 0u;
  u32 width_ = 0u;
  u32 height_ = 0u;

  struct HistoryTarget {
    rhi::TextureHandle texture{};
    u32 slot = 0u;
  };

  rhi::ShaderHandle taa_vs_{};
  rhi::ShaderHandle taa_fs_{};
  rhi::PipelineHandle taa_pipeline_{};
  rhi::SamplerHandle point_sampler_{};
  u32 point_sampler_slot_ = 0u;
  std::array<HistoryTarget, 2u> taa_history_{};
  u32 taa_history_index_ = 0u;
  bool taa_history_valid_ = false;
  rhi::ShaderHandle fxaa_vs_{};
  rhi::ShaderHandle fxaa_fs_{};
  rhi::PipelineHandle fxaa_pipeline_{};
  rhi::PipelineHandle tonemap_ldr_pipeline_{};
  rhi::TextureHandle ldr_interm_{};
  u32 ldr_interm_slot_ = 0u;
  u32 grain_frame_ = 0u;
};

} // namespace mosaic::gfx_3d
