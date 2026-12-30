#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <array>
#include <string_view>
#include <vector>

namespace mosaic {
class Assets;
}
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/texture_utils.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx_3d {

class GpuCullPass;
struct GpuHzbInput;

/// Material flag bits packed into the low 16 bits of ForwardDrawPush::slots1.y. Parallax applies to
/// GPU-driven draws only.
inline constexpr u32 kForwardFlagSkipShadowReceive = 1u << 0u;
inline constexpr u32 kForwardFlagSkipFog = 1u << 1u;
inline constexpr u32 kForwardFlagAlphaClip = 1u << 2u;
inline constexpr u32 kForwardFlagDoubleSided = 1u << 3u;
inline constexpr u32 kForwardFlagAlphaBlend = 1u << 4u;
inline constexpr u32 kForwardFlagGpuDriven = 1u << 5u;
inline constexpr u32 kForwardFlagParallax = 1u << 6u;

/// Output color space / HDR modes stored in FrameUniforms::slots.z.
inline constexpr u32 kOutputModeLdrUnorm = 0u;
inline constexpr u32 kOutputModeLdrSrgb = 1u;
inline constexpr u32 kOutputModeLinearHdr = 2u;

/// Directional shadow sampling modes stored in FrameUniforms::slots.w.
inline constexpr u32 kShadowModeNone = 0u;
inline constexpr u32 kShadowModeSingle = 1u;
inline constexpr u32 kShadowModeCsm4 = 2u;

/// 736-byte bindless per-frame uniform payload shared by forward_pbr.slang and sky_dome.slang.
struct alignas(16) FrameUniforms {
  glm::mat4 view_proj{1.0f};
  glm::mat4 inv_view_proj{1.0f};
  glm::mat4 light_vp{1.0f};
  std::array<glm::mat4, 4> cascade_vp{glm::mat4{1.0f}, glm::mat4{1.0f}, glm::mat4{1.0f},
                                      glm::mat4{1.0f}};
  /// View-space end distance of each cascade.
  glm::vec4 cascade_splits{12.0f, 32.0f, 80.0f, 200.0f};
  /// xyz: world camera position, w: fog density.
  glm::vec4 cam_pos{0.0f};
  /// xyz: direction toward sun, w: intensity.
  glm::vec4 sun_dir{0.0f, 1.0f, 0.0f, 1.0f};
  /// rgb: linear sun color, a: exposure.
  glm::vec4 sun_color{1.0f};
  /// rgb: zenith color, a: ambient.
  glm::vec4 sky_zenith{0.18f, 0.42f, 0.85f, 0.50f};
  /// rgb: horizon color, a: fog height falloff.
  glm::vec4 sky_horizon{0.76f, 0.82f, 0.90f, 0.14f};
  /// rgb: ground color, a: fog start distance.
  glm::vec4 ground_col{0.22f, 0.20f, 0.17f, 22.0f};
  /// x: shadow tex, y: shadow cmp sampler, z: output_mode, w: shadow_mode.
  glm::uvec4 slots{0u};
  glm::mat4 view{1.0f};
  /// x: z_near, y: z_far, z: viewport_w, w: viewport_h.
  glm::vec4 cluster_params{0.1f, 200.0f, 1100.0f, 900.0f};
  /// x: lights_ssbo_slot, y: grid_ssbo_slot, z: indices_ssbo_slot, w: cluster_enabled.
  glm::uvec4 cluster_slots{0u};
  /// x: env_cube_bindless, y: brdf_lut_bindless, z: env_mip_count, w: ibl_sampler_bindless.
  glm::uvec4 ibl_slots{0u};
  glm::vec4 cascade_texel_sizes{0.015f, 0.04f, 0.10f, 0.25f};
  /// x: ambient occlusion texture slot, y: ao_sampler | (strength_u16 << 16), z: shadow atlas
  /// resolution, w: velocity slot.
  glm::uvec4 post_slots{0u};
  /// World-space plane; fragments with dot(xyz, p) + w < 0 are discarded and all zero disables. The
  /// opaque entry point used after a depth pre-pass ignores it.
  glm::vec4 clip_plane{0.0f, 0.0f, 0.0f, 0.0f};

  /// Sets view, view_proj, its inverse and the world camera position.
  FrameUniforms &SetCamera(const glm::mat4 &view_m, const glm::mat4 &proj_m, const glm::vec3 &pos,
                           f32 fog_density = 0.0f) noexcept {
    view = view_m;
    view_proj = proj_m * view_m;
    inv_view_proj = glm::inverse(view_proj);
    cam_pos = glm::vec4(pos, fog_density);
    return *this;
  }

  /// dir_to_sun should be unit length; the exposure in sun_color.a is kept.
  FrameUniforms &SetSun(const glm::vec3 &dir_to_sun, const glm::vec3 &color,
                        f32 intensity) noexcept {
    sun_dir = glm::vec4(dir_to_sun, intensity);
    sun_color = glm::vec4(color, sun_color.a);
    return *this;
  }

  /// Exposure multiplier applied before in-shader tone mapping on the LDR output path (stored in
  /// sun_color.a). Ambient strength is sky_zenith.a.
  FrameUniforms &SetExposure(f32 exposure) noexcept {
    sun_color.a = exposure;
    return *this;
  }

  /// atlas_res is the full atlas side in texels (CascadeShadowPass::AtlasResolution).
  FrameUniforms &SetShadows(const CascadeShadowData &cascades, u32 shadow_tex_slot,
                            u32 shadow_sampler_slot, u32 atlas_res,
                            u32 shadow_mode = kShadowModeCsm4) noexcept {
    light_vp = cascades.light_vp[0];
    cascade_vp = cascades.light_vp;
    cascade_splits = glm::vec4(cascades.split_depths[0], cascades.split_depths[1],
                               cascades.split_depths[2], cascades.split_depths[3]);
    cascade_texel_sizes = glm::vec4(cascades.texel_sizes[0], cascades.texel_sizes[1],
                                    cascades.texel_sizes[2], cascades.texel_sizes[3]);
    slots.x = shadow_tex_slot;
    slots.y = shadow_sampler_slot;
    slots.w = shadow_mode;
    post_slots.z = atlas_res;
    return *this;
  }

  /// HDR output is linear; otherwise swapchain_format decides whether the shader encodes sRGB
  /// itself.
  FrameUniforms &SetOutputMode(rhi::Format swapchain_format, bool hdr_enabled) noexcept {
    const bool is_srgb = (swapchain_format == rhi::Format::R8G8B8A8_UNORM_SRGB ||
                          swapchain_format == rhi::Format::B8G8R8A8_UNORM_SRGB);
    slots.z =
        hdr_enabled ? kOutputModeLinearHdr : (is_srgb ? kOutputModeLdrSrgb : kOutputModeLdrUnorm);
    return *this;
  }

  FrameUniforms &SetClustered(f32 near_z, f32 far_z, u32 viewport_w, u32 viewport_h,
                              u32 lights_slot, u32 grid_slot, u32 indices_slot,
                              bool enabled) noexcept {
    cluster_params =
        glm::vec4(near_z, far_z, static_cast<f32>(viewport_w), static_cast<f32>(viewport_h));
    cluster_slots = enabled ? glm::uvec4(lights_slot, grid_slot, indices_slot, 1u) : glm::uvec4(0u);
    return *this;
  }

  FrameUniforms &SetIbl(u32 env_cube_slot, u32 brdf_lut_slot, u32 env_mip_count,
                        u32 sampler_slot) noexcept {
    ibl_slots = glm::uvec4(env_cube_slot, brdf_lut_slot, env_mip_count, sampler_slot);
    return *this;
  }

  /// strength is clamped to [0, 1]; a zero texture or sampler slot disables occlusion.
  FrameUniforms &SetSsao(u32 ao_tex_slot, u32 ao_sampler_slot, f32 strength) noexcept {
    const f32 clamped = (strength < 0.0f) ? 0.0f : (strength > 1.0f ? 1.0f : strength);
    const u32 strength_u16 = static_cast<u32>(clamped * 65535.0f + 0.5f);
    post_slots.x = ao_tex_slot;
    post_slots.y = (ao_tex_slot != 0u && ao_sampler_slot != 0u)
                       ? ((ao_sampler_slot & 0xFFFFu) | (strength_u16 << 16u))
                       : 0u;
    return *this;
  }

  FrameUniforms &SetVelocitySlot(u32 velocity_slot) noexcept {
    post_slots.w = velocity_slot;
    return *this;
  }

  FrameUniforms &SetClipPlane(const glm::vec4 &plane) noexcept {
    clip_plane = plane;
    return *this;
  }
};
static_assert(sizeof(FrameUniforms) == 736u, "FrameUniforms must remain 736 bytes.");

/// 128-byte per-draw push constant payload matching forward_pbr.slang. For GPU-driven draws
/// slots0.y is the object buffer slot, slots0.z the base instance offset and slots1.y carries
/// kForwardFlagGpuDriven.
struct alignas(16) ForwardDrawPush {
  glm::mat4 model{1.0f};
  /// rgb: albedo tint, a: roughness.
  glm::vec4 base_color{1.0f};
  /// x: reserved (0.0), y: metallic, z: emissive_strength, w: uv_scale.
  glm::vec4 material{0.0f};
  /// x: frame_ubo_slot, y: albedo_bindless, z: normal_bindless, w: orm_bindless.
  glm::uvec4 slots0{0u};
  /// x: sampler_bindless | (custom_data_slot << 16), y: flags | (transparency_unorm16 << 16), z:
  /// normal_scale_bits, w: emissive_bindless | (alpha_cutoff_unorm16 << 16).
  glm::uvec4 slots1{0u};
};
static_assert(sizeof(ForwardDrawPush) == 128u, "ForwardDrawPush must remain 128 bytes.");
static_assert(sizeof(ForwardDrawPush) <= rhi::MaxPushConstants,
              "ForwardDrawPush exceeds RHI push constant limit.");

/// Ring of host-written uniform buffers registered in the bindless UniformBuffer table, one per
/// frame in flight. The device must outlive a created buffer.
class MOSAIC_GFX_3D_API FrameUniformBuffer {
public:
  static constexpr u32 kFramesInFlight = 3u;

  FrameUniformBuffer() = default;
  FrameUniformBuffer(const FrameUniformBuffer &) = delete;
  FrameUniformBuffer &operator=(const FrameUniformBuffer &) = delete;
  FrameUniformBuffer(FrameUniformBuffer &&other) noexcept;
  FrameUniformBuffer &operator=(FrameUniformBuffer &&other) noexcept;
  ~FrameUniformBuffer() noexcept;

  [[nodiscard]] static Result<FrameUniformBuffer> Create(rhi::RhiDevice &device);
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Writes uniforms into the next ring slot, which Slot() and Handle() then name, and protects
  /// that slot until the GPU has finished with this frame, so call it once per frame before adding
  /// the passes that read it. Blocks while the slot is still in use. No-op on a skipped frame. The
  /// object must not be moved or destroyed before EndFrame returns.
  [[nodiscard]] VoidResult Update(gfx::FrameBuilder &frame, const FrameUniforms &uniforms);

  [[nodiscard]] rhi::BufferHandle Handle() const noexcept { return buffers_[frame_cursor_]; }
  [[nodiscard]] u32 Slot() const noexcept { return slots_[frame_cursor_]; }
  [[nodiscard]] rhi::BoundBuffer Current() const noexcept {
    return {.handle = Handle(), .slot = Slot()};
  }

private:
  void Release(rhi::RhiDevice &device) noexcept;
  rhi::RhiDevice *device_ = nullptr;
  std::array<rhi::BufferHandle, kFramesInFlight> buffers_{};
  std::array<u32, kFramesInFlight> slots_{};
  std::array<rhi::TimelinePoint, kFramesInFlight> slot_fences_{};
  u32 frame_cursor_ = 0u;
};

/// Creation descriptor for CascadeShadowPass.
struct CascadeShadowDesc {
  /// Side of one cascade in texels, non-zero; the atlas side is twice this.
  u32 cascade_resolution = 1024u;
};

/// Per-frame inputs of CascadeShadowPass.
struct CascadeShadowInput {
  /// Must stay unchanged until EndFrame returns.
  const GpuScene *scene = nullptr;
  CascadeShadowData cascades{};
  u32 layer_mask = 0xFFFFFFFFu;
  /// Non-null selects the GPU-driven path: cull compacts per-cascade indirect draws and the atlas
  /// is rendered with DrawIndexedIndirectCount. Must not be shared with the main-view cull.
  GpuCullPass *cull = nullptr;
  /// Buffers the scene's geometry depends on, e.g. a compute-skinned vertex buffer.
  std::span<const gfx::GraphHandle> reads{};
  /// Written while the graph executes.
  GpuScene::FrameStats *out_stats = nullptr;
};

/// 4-cascade directional shadow atlas: a 2x2 Reverse-Z D32_FLOAT texture with a comparison sampler,
/// cascades ordered left to right then top to bottom. Transparent and additive materials cast no
/// shadow. The device must outlive the pass, and the pass must not be moved or destroyed between
/// AddToGraph and EndFrame.
class MOSAIC_GFX_3D_API CascadeShadowPass {
public:
  CascadeShadowPass() = default;
  CascadeShadowPass(const CascadeShadowPass &) = delete;
  CascadeShadowPass &operator=(const CascadeShadowPass &) = delete;
  CascadeShadowPass(CascadeShadowPass &&other) noexcept;
  CascadeShadowPass &operator=(CascadeShadowPass &&other) noexcept;
  ~CascadeShadowPass() noexcept;

  [[nodiscard]] static Result<CascadeShadowPass>
  Create(rhi::RhiDevice &device, const Assets &assets, const CascadeShadowDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept;

  /// Renders all 4 cascade quadrants of the atlas (cleared to Reverse-Z far) and returns the atlas
  /// handle for lighting passes to read. Without a cull pass, casters too small to cover a few
  /// shadow texels are skipped. Returns an invalid handle on a skipped frame, an invalid pass or
  /// without a scene.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame,
                                            const CascadeShadowInput &input);

  /// Caller-owned pipeline matching the push constants of shadow_depth.slang, used for every
  /// caster; an empty handle restores the built-in ones.
  void SetCustomPipeline(rhi::PipelineHandle pipeline) noexcept;

  [[nodiscard]] rhi::TextureHandle ShadowTexture() const noexcept { return shadow_tex_; }
  [[nodiscard]] rhi::SamplerHandle ShadowSampler() const noexcept { return shadow_sampler_; }
  [[nodiscard]] u32 ShadowTextureBindless() const noexcept { return texture_slot_; }
  [[nodiscard]] u32 ShadowSamplerBindless() const noexcept { return sampler_slot_; }
  [[nodiscard]] u32 CascadeResolution() const noexcept { return cascade_res_; }
  [[nodiscard]] u32 AtlasResolution() const noexcept { return atlas_res_; }
  [[nodiscard]] rhi::PipelineHandle Pipeline() const noexcept {
    return custom_pipeline_ ? custom_pipeline_ : default_pipeline_;
  }

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets, u32 cascade_res);
  void Release(rhi::RhiDevice &device) noexcept;
  GpuScene::FrameStats Record(rhi::CommandEncoder &enc, const GpuScene &scene,
                              const CascadeShadowData &cascades, u32 layer_mask) const;
  GpuScene::FrameStats RecordIndirect(rhi::CommandEncoder &enc, const GpuCullPass &shadow_cull,
                                      const CascadeShadowData &cascades) const;
  [[nodiscard]] gfx::GraphHandle AddIndirect(gfx::FrameBuilder &frame,
                                             const CascadeShadowInput &input);

  rhi::RhiDevice *device_ = nullptr;
  rhi::TextureHandle shadow_tex_{};
  rhi::SamplerHandle shadow_sampler_{};
  rhi::ShaderHandle shadow_vs_{};
  rhi::ShaderHandle shadow_fs_{};
  rhi::PipelineHandle default_pipeline_{};
  rhi::PipelineHandle alpha_clip_pipeline_{};
  rhi::PipelineHandle alpha_clip_double_sided_pipeline_{};
  rhi::PipelineHandle custom_pipeline_{};
  u32 texture_slot_ = 0u;
  u32 sampler_slot_ = 0u;
  struct ShadowCandidate {
    const RenderObject *obj = nullptr;
    const GpuMesh *mesh = nullptr;
    const GpuMaterial *mat = nullptr;
    rhi::PipelineHandle pipeline{};
    glm::vec3 world_min{0.0f};
    glm::vec3 world_max{0.0f};
    f32 world_radius = 0.0f;
    bool has_valid_aabb = false;
    bool alpha_clip = false;
    bool double_sided = false;
  };

  u32 cascade_res_ = 0u;
  u32 atlas_res_ = 0u;
  mutable std::vector<ShadowCandidate> scratch_candidates_{};
};

/// Image-based lighting sampled by the forward pass. The slots are bindless indices for
/// FrameUniforms::SetIbl; a default value disables IBL.
struct IblInput {
  rhi::TextureHandle environment{};
  rhi::TextureHandle brdf_lut{};
  rhi::SamplerHandle sampler{};
  u32 environment_slot = 0u;
  u32 brdf_lut_slot = 0u;
  u32 environment_mips = 0u;
  u32 sampler_slot = 0u;

  [[nodiscard]] static IblInput From(const gfx::ProceduralIblResources &ibl) noexcept {
    return {.environment = ibl.env_cubemap.texture,
            .brdf_lut = ibl.brdf_lut.texture,
            .sampler = ibl.sampler,
            .environment_slot = ibl.env_cubemap.bindless_slot,
            .brdf_lut_slot = ibl.brdf_lut.bindless_slot,
            .environment_mips = ibl.env_cubemap.mip_levels,
            .sampler_slot = ibl.sampler_bindless};
  }
};

/// Creation descriptor for ForwardPbrPass. The formats pre-build the pipeline variants; AddToGraph
/// rebuilds them when its targets differ.
struct ForwardPbrDesc {
  rhi::Format color_format = rhi::Format::R16G16B16A16_FLOAT;
  rhi::Format depth_format = rhi::Format::D32_FLOAT;
};

/// Per-frame inputs of ForwardPbrPass.
struct ForwardPbrInput {
  /// Must stay unchanged until EndFrame returns.
  const GpuScene *scene = nullptr;
  /// GPU-driven draws are taken from cull_pass when cull_indirect is its AddToGraph result.
  /// Otherwise the queue is drawn from the CPU, without frustum culling.
  const GpuCullPass *cull_pass = nullptr;
  gfx::GraphHandle cull_indirect{};
  rhi::BoundBuffer frame_ubo{};
  glm::vec3 camera_pos{0.0f};
  /// Vertical, radians; with camera_pos it picks LODs on the CPU path.
  f32 fovy_rad = 1.04719755f;
  /// CPU path only; with GPU culling the cull pass has already filtered.
  u32 layer_mask = 0xFFFFFFFFu;
  gfx::GraphHandle color_target{};
  gfx::GraphHandle depth_target{};
  /// Supplying both msaa targets renders with 4 samples and resolves into color_target and
  /// depth_target.
  gfx::GraphHandle msaa_color_target{};
  gfx::GraphHandle msaa_depth_target{};
  /// Results of the passes this one samples; invalid handles are ignored.
  gfx::GraphHandle shadow_map{};
  gfx::GraphHandle light_grid{};
  gfx::GraphHandle ambient_occlusion{};
  IblInput ibl{};
  /// Selects which draw lists are emitted by this pass invocation.
  enum class DrawSubset : u8 { All, OpaqueOnly, TransparentOnly };
  DrawSubset subset = DrawSubset::All;
  /// Keep color_target's contents instead of clearing; ignored with MSAA.
  bool load_existing_color = false;
  /// Keep depth_target's contents instead of clearing; ignored with MSAA.
  bool load_existing_depth = false;
  /// GPU-driven opaque draws then test for equal depth without writing it.
  bool depth_prepass_active = false;
  /// Extra graph textures sampled in the fragment shader (e.g. scene color/depth snapshots).
  std::span<const gfx::GraphHandle> extra_reads{};
  /// Optional explicit pass ordering dependency passed to PassBuilder::After.
  std::string_view after_pass{};
  /// Linear RGBA the color target is cleared to.
  std::array<f32, 4> clear_color{0.10f, 0.14f, 0.21f, 1.0f};
  GpuScene::FrameStats *out_stats = nullptr;
  std::string_view pass_name = "ForwardPBR";
};

/// Forward PBR pass drawing GpuScene objects with forward_pbr.slang pipeline variants, a material's
/// custom pipeline or a pass-wide override. The device must outlive the pass, and the pass must not
/// be moved or destroyed between AddToGraph and EndFrame.
class MOSAIC_GFX_3D_API ForwardPbrPass {
public:
  ForwardPbrPass() = default;
  ForwardPbrPass(const ForwardPbrPass &) = delete;
  ForwardPbrPass &operator=(const ForwardPbrPass &) = delete;
  ForwardPbrPass(ForwardPbrPass &&other) noexcept;
  ForwardPbrPass &operator=(ForwardPbrPass &&other) noexcept;
  ~ForwardPbrPass() noexcept;

  [[nodiscard]] static Result<ForwardPbrPass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                     const ForwardPbrDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Draws the scene into the targets and returns color_target. Returns an invalid handle on a
  /// skipped frame, an invalid pass or without scene, color or depth target.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const ForwardPbrInput &input);

  /// Replaces the vertex or fragment shader and rebuilds the built-in pipelines. On success the
  /// pass owns new_shader; on failure the old shader stays and new_shader is still the caller's.
  /// A new fragment shader also serves the depth pre-pass and tessellated variants.
  [[nodiscard]] VoidResult ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                        rhi::ShaderHandle new_shader);

  /// Caller-owned pipeline used instead of the built-in variants; a material's custom_pipeline
  /// still wins. It must take ForwardDrawPush and match the target formats and sample count. An
  /// empty handle restores the built-in variants.
  void SetCustomPipeline(rhi::PipelineHandle pipeline) noexcept;

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                const ForwardPbrDesc &desc);
  void Release(rhi::RhiDevice &device) noexcept;
  [[nodiscard]] VoidResult RecreateForFormat(rhi::RhiDevice &device, rhi::Format color_format,
                                             rhi::Format depth_format, u32 samples = 1u);
  [[nodiscard]] bool HasPipelines() const noexcept;
  GpuScene::FrameStats Record(rhi::CommandEncoder &enc, const GpuScene &scene, u32 frame_ubo_slot,
                              const glm::vec3 &cam_pos, f32 fovy_rad, u32 layer_mask,
                              ForwardPbrInput::DrawSubset subset) const;
  /// One DrawIndexedIndirectCount per unique (pipeline, VB, IB) bucket of cull_pass.
  GpuScene::FrameStats RecordGpuDriven(rhi::CommandEncoder &enc, const GpuCullPass &cull_pass,
                                       u32 frame_ubo_slot, bool depth_prepass_active,
                                       ForwardPbrInput::DrawSubset subset) const;

  rhi::RhiDevice *device_ = nullptr;
  rhi::ShaderHandle vertex_shader_{};
  rhi::ShaderHandle fragment_shader_{};
  rhi::ShaderHandle opaque_fragment_shader_{};
  rhi::ShaderHandle tess_vs_{};
  rhi::ShaderHandle tess_hs_{};
  rhi::ShaderHandle tess_ds_{};
  rhi::PipelineHandle opaque_cull_back_{};
  rhi::PipelineHandle opaque_tessellated_{};
  rhi::PipelineHandle opaque_double_sided_{};
  rhi::PipelineHandle opaque_cull_back_prepass_{};
  rhi::PipelineHandle opaque_double_sided_prepass_{};
  rhi::PipelineHandle transparent_cull_back_{};
  rhi::PipelineHandle transparent_double_sided_{};
  rhi::PipelineHandle additive_cull_back_{};
  rhi::PipelineHandle additive_double_sided_{};
  rhi::PipelineHandle custom_pipeline_{};
  enum class PipelineVariant : u8 {
    OpaqueCullBack = 0u,
    OpaqueDoubleSided = 1u,
    TransparentCullBack = 2u,
    TransparentDoubleSided = 3u,
    AdditiveCullBack = 4u,
    AdditiveDoubleSided = 5u,
  };

  struct DrawItem {
    u32 object_index = 0u;
    MeshHandle mesh_handle{};
    MaterialHandle material{};
    u64 indirect_offset = 0u;
    const GpuMesh *mesh = nullptr;
    rhi::PipelineHandle custom_pipeline{};
    PipelineVariant variant = PipelineVariant::OpaqueCullBack;
    f32 dist_sq = 0.0f;
  };

  rhi::Format color_format_ = rhi::Format::UNKNOWN;
  rhi::Format depth_format_ = rhi::Format::UNKNOWN;
  u32 samples_ = 1u;
  mutable std::vector<DrawItem> opaque_draws_{};
  mutable std::vector<DrawItem> transparent_draws_{};
};

/// Creation descriptor for SkyDomePass; see ForwardPbrDesc.
struct SkyDomeDesc {
  rhi::Format color_format = rhi::Format::R16G16B16A16_FLOAT;
  rhi::Format depth_format = rhi::Format::D32_FLOAT;
};

/// Per-frame inputs of SkyDomePass.
struct SkyDomeInput {
  gfx::GraphHandle color_target{};
  gfx::GraphHandle depth_target{};
  rhi::BoundBuffer frame_ubo{};
  std::string_view pass_name = "SkyDome";
  std::string_view after_pass{};
};

/// Procedural sky drawn at the Reverse-Z far plane (z = 0) with sky_dome.slang or a caller-supplied
/// pipeline. The device must outlive the pass, and the pass must not be moved or destroyed between
/// AddToGraph and EndFrame.
class MOSAIC_GFX_3D_API SkyDomePass {
public:
  SkyDomePass() = default;
  SkyDomePass(const SkyDomePass &) = delete;
  SkyDomePass &operator=(const SkyDomePass &) = delete;
  SkyDomePass(SkyDomePass &&other) noexcept;
  SkyDomePass &operator=(SkyDomePass &&other) noexcept;
  ~SkyDomePass() noexcept;

  [[nodiscard]] static Result<SkyDomePass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                  const SkyDomeDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Fills color_target where depth_target is at Reverse-Z far and returns color_target. The
  /// targets must be single-sampled. Returns an invalid handle on a skipped frame, an invalid pass
  /// or a missing target.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const SkyDomeInput &input);

  /// Replaces the vertex or fragment shader and rebuilds the pipeline. On success the pass owns
  /// new_shader; on failure the old shader stays and new_shader is still the caller's.
  [[nodiscard]] VoidResult ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                        rhi::ShaderHandle new_shader);

  /// Caller-owned replacement pipeline; an empty handle restores the built-in one.
  void SetCustomPipeline(rhi::PipelineHandle pipeline) noexcept;

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                const SkyDomeDesc &desc);
  void Release(rhi::RhiDevice &device) noexcept;
  [[nodiscard]] VoidResult RecreateForFormat(rhi::RhiDevice &device, rhi::Format color_format,
                                             rhi::Format depth_format, u32 samples = 1u);
  void Record(rhi::CommandEncoder &enc, u32 frame_ubo_slot) const;

  rhi::RhiDevice *device_ = nullptr;
  rhi::ShaderHandle vertex_shader_{};
  rhi::ShaderHandle fragment_shader_{};
  rhi::PipelineHandle default_pipeline_{};
  rhi::PipelineHandle custom_pipeline_{};
  rhi::Format color_format_ = rhi::Format::UNKNOWN;
  rhi::Format depth_format_ = rhi::Format::UNKNOWN;
  u32 samples_ = 1u;
};

/// Creation descriptor for DepthVelocityPass.
struct DepthVelocityDesc {};

struct alignas(16) DepthVelocityFrameData {
  glm::mat4 curr_vp_jittered{1.0f};
  glm::mat4 curr_vp_unjittered{1.0f};
  glm::mat4 prev_vp_unjittered{1.0f};
  glm::vec4 clip_plane{0.0f};
};
static_assert(sizeof(DepthVelocityFrameData) == 208u);

/// Per-frame inputs of DepthVelocityPass. The matrices are world to clip.
struct DepthVelocityInput {
  const GpuCullPass *cull_pass = nullptr;
  /// cull_pass's AddToGraph result.
  gfx::GraphHandle cull_indirect{};
  gfx::GraphHandle depth_target{};
  glm::mat4 curr_vp_jittered{1.0f};
  glm::mat4 curr_vp_unjittered{1.0f};
  glm::mat4 prev_vp_unjittered{1.0f};
  glm::vec4 clip_plane{0.0f};
  bool write_velocity = true;
};

/// Reverse-Z depth and motion vector (R16G16_FLOAT) pre-pass over GpuCullPass's opaque indirect
/// draws. Velocity is current minus previous UV, computed without jitter, using prev_model and
/// previous-frame skinned vertices; depth is written with the jittered matrix. The device must
/// outlive the pass, and the pass must not be moved or destroyed between AddToGraph and EndFrame.
class MOSAIC_GFX_3D_API DepthVelocityPass {
public:
  static constexpr rhi::Format kVelocityFormat = rhi::Format::R16G16_FLOAT;
  static constexpr u32 kFramesInFlight = 3u;

  DepthVelocityPass() = default;
  DepthVelocityPass(const DepthVelocityPass &) = delete;
  DepthVelocityPass &operator=(const DepthVelocityPass &) = delete;
  DepthVelocityPass(DepthVelocityPass &&other) noexcept;
  DepthVelocityPass &operator=(DepthVelocityPass &&other) noexcept;
  ~DepthVelocityPass() noexcept;

  [[nodiscard]] static Result<DepthVelocityPass>
  Create(rhi::RhiDevice &device, const Assets &assets, const DepthVelocityDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Clears and writes depth_target and returns the frame-sized velocity texture (invalid when
  /// write_velocity is false, on a skipped frame, or on missing input).
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame,
                                            const DepthVelocityInput &input);

  [[nodiscard]] rhi::TextureHandle VelocityTexture() const noexcept { return velocity_tex_; }
  [[nodiscard]] u32 VelocityBindlessSlot() const noexcept { return velocity_slot_; }
  [[nodiscard]] u32 Width() const noexcept { return width_; }
  [[nodiscard]] u32 Height() const noexcept { return height_; }

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets);
  void Release(rhi::RhiDevice &device) noexcept;
  [[nodiscard]] VoidResult EnsureSize(rhi::RhiDevice &device, u32 width, u32 height);
  [[nodiscard]] VoidResult RecordGpuDriven(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                           const DepthVelocityInput &input,
                                           rhi::TextureHandle depth_tex, u32 width, u32 height,
                                           bool record_timestamp);

  rhi::RhiDevice *device_ = nullptr;
  rhi::ShaderHandle vs_{};
  rhi::ShaderHandle fs_{};
  rhi::ShaderHandle fs_depth_only_{};
  /// [0..2]: vel (back, ds, tess), [3..5]: depth VS-only, [6..7]: depth alpha-clip (back, ds).
  std::array<rhi::PipelineHandle, 8> pipes_{};
  rhi::TextureHandle velocity_tex_{};
  u32 velocity_slot_ = 0u;
  u32 width_ = 0u;
  u32 height_ = 0u;
  gfx::UploadStorageRing<DepthVelocityFrameData, kFramesInFlight> frame_ring_{};
  u32 frame_cursor_ = 0u;
};

/// Creation descriptor for HzbPyramidPass.
struct HzbPyramidDesc {};

/// Per-frame inputs of HzbPyramidPass.
struct HzbPyramidInput {
  /// Reverse-Z depth of the frame's size.
  gfx::GraphHandle depth{};
  std::string_view after_pass{};
};

/// Builds a min-depth (conservative under Reverse-Z) Hi-Z pyramid in the mips of one R32_FLOAT
/// texture, mip 0 being half the frame size, for occlusion culling in cull.slang. The device must
/// outlive the pass, and the pass must not be moved or destroyed between AddToGraph and EndFrame.
class MOSAIC_GFX_3D_API HzbPyramidPass {
public:
  static constexpr u32 kMaxMips = 10u;

  HzbPyramidPass() = default;
  HzbPyramidPass(const HzbPyramidPass &) = delete;
  HzbPyramidPass &operator=(const HzbPyramidPass &) = delete;
  HzbPyramidPass(HzbPyramidPass &&other) noexcept;
  HzbPyramidPass &operator=(HzbPyramidPass &&other) noexcept;
  ~HzbPyramidPass() noexcept;

  [[nodiscard]] static Result<HzbPyramidPass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                     const HzbPyramidDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Builds every mip from input.depth and returns the pyramid; an invalid handle on a skipped
  /// frame or missing input.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const HzbPyramidInput &input);

  /// Occlusion inputs for this frame's cull, referring to the pyramid built last frame, so call it
  /// before this frame's AddToGraph. prev_view_proj is that frame's view_proj. Invalid when nothing
  /// was built at the frame's size, or when valid is false (e.g. after a camera cut).
  [[nodiscard]] GpuHzbInput BuildCullInput(const gfx::FrameBuilder &frame,
                                           const glm::mat4 &prev_view_proj,
                                           bool valid) const noexcept;
  [[nodiscard]] u32 MipCount() const noexcept { return mip_count_; }
  [[nodiscard]] u32 BaseWidth() const noexcept { return base_width_; }
  [[nodiscard]] u32 BaseHeight() const noexcept { return base_height_; }

private:
  struct MipLevel {
    rhi::TextureViewHandle view{};
    u32 srv_slot = 0u;
    u32 uav_slot = 0u;
    u32 width = 0u;
    u32 height = 0u;
  };

  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets);
  void Release(rhi::RhiDevice &device) noexcept;
  [[nodiscard]] VoidResult EnsureSize(rhi::RhiDevice &device, u32 depth_width, u32 depth_height);
  [[nodiscard]] VoidResult Record(rhi::CommandEncoder &enc, rhi::TextureHandle depth_tex,
                                  u32 depth_slot, u32 depth_width, u32 depth_height,
                                  bool record_timestamp);
  void DestroyMips(rhi::RhiDevice &device) noexcept;

  rhi::RhiDevice *device_ = nullptr;
  rhi::ShaderHandle cs_{};
  rhi::PipelineHandle pipeline_{};
  rhi::SamplerHandle sampler_{};
  u32 sampler_slot_ = 0u;
  rhi::TextureHandle texture_{};
  std::array<MipLevel, kMaxMips> mips_{};
  u32 mip_count_ = 0u;
  u32 base_width_ = 0u;
  u32 base_height_ = 0u;
};

} // namespace mosaic::gfx_3d
