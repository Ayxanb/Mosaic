#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include "gfx_3d_log.hpp"

namespace mosaic::gfx_3d {

namespace {

[[nodiscard]] ForwardDrawPush BuildForwardDrawPush(const RenderObject &obj, const GpuMaterial *mat,
                                                   u32 frame_ubo_slot,
                                                   u32 vertex_buffer_slot) noexcept {
  const glm::vec3 albedo = (mat != nullptr) ? glm::vec3(mat->base_color) : glm::vec3{1.0f};
  const f32 base_alpha = (mat != nullptr) ? mat->base_color.a : 1.0f;
  const f32 roughness = (mat != nullptr) ? mat->roughness : 0.5f;
  const f32 metallic = (mat != nullptr) ? mat->metallic : 0.0f;
  const f32 emissive = (mat != nullptr) ? mat->emissive_strength : 0.0f;
  const f32 uv_scale = (mat != nullptr) ? mat->uv_scale : 1.0f;
  const f32 normal_scale = (mat != nullptr) ? mat->normal_scale : 1.0f;
  const f32 alpha_cutoff = (mat != nullptr) ? mat->alpha_cutoff : 0.5f;
  const u32 albedo_slot = (mat != nullptr) ? mat->albedo_bindless : 0u;
  const u32 normal_slot = (mat != nullptr) ? mat->normal_bindless : 0u;
  const u32 orm_slot = (mat != nullptr) ? mat->orm_bindless : 0u;
  const u32 sampler_slot = (mat != nullptr) ? mat->sampler_bindless : 0u;
  const u32 custom_data_slot = (mat != nullptr) ? mat->custom_data_slot : 0u;
  const u32 emissive_slot = (mat != nullptr) ? mat->emissive_bindless : 0u;

  u32 flags = 0u;
  if (mat != nullptr) {
    if (!mat->receive_shadows) {
      flags |= kForwardFlagSkipShadowReceive;
    }
    if (!mat->apply_fog) {
      flags |= kForwardFlagSkipFog;
    }
    if (mat->blend_mode == gfx::MaterialBlendMode::AlphaClip) {
      flags |= kForwardFlagAlphaClip;
    } else if (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend ||
               mat->blend_mode == gfx::MaterialBlendMode::Additive) {
      flags |= kForwardFlagAlphaBlend;
    }
    if (mat->double_sided) {
      flags |= kForwardFlagDoubleSided;
    }
  }

  const u32 transparency_unorm16 =
      static_cast<u32>(std::clamp(1.0f - base_alpha, 0.0f, 1.0f) * 65535.0f + 0.5f);
  const u32 flags_packed = (flags & 0xFFFFu) | ((transparency_unorm16 & 0xFFFFu) << 16u);

  const u32 alpha_cutoff_unorm16 =
      static_cast<u32>(std::clamp(alpha_cutoff, 0.0f, 1.0f) * 65535.0f + 0.5f);
  const u32 emissive_and_cutoff =
      (emissive_slot & 0xFFFFu) | ((alpha_cutoff_unorm16 & 0xFFFFu) << 16u);

  const glm::vec3 em_col =
      (mat != nullptr) ? glm::max(mat->emissive_color, glm::vec3(0.0f)) : glm::vec3{1.0f};
  const f32 em_peak = std::max({em_col.r, em_col.g, em_col.b, 1.0f});
  const glm::vec3 em_norm = glm::clamp(em_col / em_peak, 0.0f, 1.0f);
  const u32 em_packed = 0x01000000u | static_cast<u32>(em_norm.r * 255.0f + 0.5f) |
                        (static_cast<u32>(em_norm.g * 255.0f + 0.5f) << 8u) |
                        (static_cast<u32>(em_norm.b * 255.0f + 0.5f) << 16u);

  ForwardDrawPush pc{};
  pc.model = obj.model;
  pc.base_color = glm::vec4(albedo, roughness);
  pc.material = glm::vec4(std::bit_cast<f32>(em_packed), metallic, emissive * em_peak, uv_scale);
  const u32 sampler_and_custom = (sampler_slot & 0xFFFFu) | ((custom_data_slot & 0xFFFFu) << 16u);
  const u32 orm_and_vb = (orm_slot & 0xFFFFu) | ((vertex_buffer_slot & 0xFFFFu) << 16u);
  pc.slots0 = glm::uvec4(frame_ubo_slot, albedo_slot, normal_slot, orm_and_vb);
  pc.slots1 = glm::uvec4(sampler_and_custom, flags_packed, std::bit_cast<u32>(normal_scale),
                         emissive_and_cutoff);
  return pc;
}

} /* namespace */

/* ForwardPbrPass */

ForwardPbrPass::ForwardPbrPass(ForwardPbrPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      vertex_shader_(std::exchange(other.vertex_shader_, rhi::ShaderHandle{})),
      fragment_shader_(std::exchange(other.fragment_shader_, rhi::ShaderHandle{})),
      opaque_fragment_shader_(std::exchange(other.opaque_fragment_shader_, rhi::ShaderHandle{})),
      tess_vs_(std::exchange(other.tess_vs_, rhi::ShaderHandle{})),
      tess_hs_(std::exchange(other.tess_hs_, rhi::ShaderHandle{})),
      tess_ds_(std::exchange(other.tess_ds_, rhi::ShaderHandle{})),
      opaque_cull_back_(std::exchange(other.opaque_cull_back_, rhi::PipelineHandle{})),
      opaque_tessellated_(std::exchange(other.opaque_tessellated_, rhi::PipelineHandle{})),
      opaque_double_sided_(std::exchange(other.opaque_double_sided_, rhi::PipelineHandle{})),
      opaque_cull_back_prepass_(
          std::exchange(other.opaque_cull_back_prepass_, rhi::PipelineHandle{})),
      opaque_double_sided_prepass_(
          std::exchange(other.opaque_double_sided_prepass_, rhi::PipelineHandle{})),
      transparent_cull_back_(std::exchange(other.transparent_cull_back_, rhi::PipelineHandle{})),
      transparent_double_sided_(
          std::exchange(other.transparent_double_sided_, rhi::PipelineHandle{})),
      additive_cull_back_(std::exchange(other.additive_cull_back_, rhi::PipelineHandle{})),
      additive_double_sided_(std::exchange(other.additive_double_sided_, rhi::PipelineHandle{})),
      custom_pipeline_(std::exchange(other.custom_pipeline_, rhi::PipelineHandle{})),
      color_format_(std::exchange(other.color_format_, rhi::Format::UNKNOWN)),
      depth_format_(std::exchange(other.depth_format_, rhi::Format::UNKNOWN)),
      samples_(std::exchange(other.samples_, 1u)), opaque_draws_(std::move(other.opaque_draws_)),
      transparent_draws_(std::move(other.transparent_draws_)) {
  other.opaque_draws_.clear();
  other.transparent_draws_.clear();
}

ForwardPbrPass &ForwardPbrPass::operator=(ForwardPbrPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    vertex_shader_ = std::exchange(other.vertex_shader_, rhi::ShaderHandle{});
    fragment_shader_ = std::exchange(other.fragment_shader_, rhi::ShaderHandle{});
    opaque_fragment_shader_ = std::exchange(other.opaque_fragment_shader_, rhi::ShaderHandle{});
    tess_vs_ = std::exchange(other.tess_vs_, rhi::ShaderHandle{});
    tess_hs_ = std::exchange(other.tess_hs_, rhi::ShaderHandle{});
    tess_ds_ = std::exchange(other.tess_ds_, rhi::ShaderHandle{});
    opaque_cull_back_ = std::exchange(other.opaque_cull_back_, rhi::PipelineHandle{});
    opaque_tessellated_ = std::exchange(other.opaque_tessellated_, rhi::PipelineHandle{});
    opaque_double_sided_ = std::exchange(other.opaque_double_sided_, rhi::PipelineHandle{});
    opaque_cull_back_prepass_ =
        std::exchange(other.opaque_cull_back_prepass_, rhi::PipelineHandle{});
    opaque_double_sided_prepass_ =
        std::exchange(other.opaque_double_sided_prepass_, rhi::PipelineHandle{});
    transparent_cull_back_ = std::exchange(other.transparent_cull_back_, rhi::PipelineHandle{});
    transparent_double_sided_ =
        std::exchange(other.transparent_double_sided_, rhi::PipelineHandle{});
    additive_cull_back_ = std::exchange(other.additive_cull_back_, rhi::PipelineHandle{});
    additive_double_sided_ = std::exchange(other.additive_double_sided_, rhi::PipelineHandle{});
    custom_pipeline_ = std::exchange(other.custom_pipeline_, rhi::PipelineHandle{});
    color_format_ = std::exchange(other.color_format_, rhi::Format::UNKNOWN);
    depth_format_ = std::exchange(other.depth_format_, rhi::Format::UNKNOWN);
    samples_ = std::exchange(other.samples_, 1u);
    opaque_draws_ = std::move(other.opaque_draws_);
    transparent_draws_ = std::move(other.transparent_draws_);
    other.opaque_draws_.clear();
    other.transparent_draws_.clear();
  }
  return *this;
}

ForwardPbrPass::~ForwardPbrPass() noexcept { Destroy(); }

Result<ForwardPbrPass> ForwardPbrPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                              const ForwardPbrDesc &desc) {
  ForwardPbrPass pass;
  if (auto r = pass.Init(device, assets, desc); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult ForwardPbrPass::Init(rhi::RhiDevice &device, const Assets &assets,
                                const ForwardPbrDesc &desc) {
  device_ = &device;

  auto vs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/forward_pbr.vertex.spv",
                                      rhi::ShaderStage::Vertex, sizeof(ForwardDrawPush));
  if (!vs_res) {
    return std::unexpected(vs_res.error());
  }
  vertex_shader_ = *vs_res;

  auto fs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/forward_pbr.fragment.spv",
                                      rhi::ShaderStage::Fragment, sizeof(ForwardDrawPush));
  if (!fs_res) {
    return std::unexpected(fs_res.error());
  }
  fragment_shader_ = *fs_res;

  /* Optional Early-Z opaque fragment shader (no discard); falls back to fragment_shader_. */
  if (auto ofs_res =
          gfx::LoadShaderModule(device, assets, "assets/shaders/forward_pbr_opaque.fragment.spv",
                                rhi::ShaderStage::Fragment, sizeof(ForwardDrawPush));
      ofs_res) {
    opaque_fragment_shader_ = *ofs_res;
  }
  /* Optional hardware tessellation stages; gracefully falls back when unsupported or unbuilt. */
  if (device.GetCaps().tessellation_shader) {
    auto tvs = gfx::LoadShaderModule(device, assets, "assets/shaders/forward_pbr_tess.vertex.spv",
                                     rhi::ShaderStage::Vertex, sizeof(ForwardDrawPush));
    auto ths = gfx::LoadShaderModule(device, assets, "assets/shaders/forward_pbr_tess.hull.spv",
                                     rhi::ShaderStage::Hull, sizeof(ForwardDrawPush));
    auto tds = gfx::LoadShaderModule(device, assets, "assets/shaders/forward_pbr_tess.domain.spv",
                                     rhi::ShaderStage::Domain, sizeof(ForwardDrawPush));
    if (tvs && ths && tds) {
      tess_vs_ = *tvs;
      tess_hs_ = *ths;
      tess_ds_ = *tds;
    } else {
      if (tvs) {
        (void)device.Destroy(*tvs);
      }
      if (ths) {
        (void)device.Destroy(*ths);
      }
      if (tds) {
        (void)device.Destroy(*tds);
      }
    }
  }

  if (desc.color_format != rhi::Format::UNKNOWN) {
    return RecreateForFormat(device, desc.color_format, desc.depth_format);
  }
  return {};
}

VoidResult ForwardPbrPass::RecreateForFormat(rhi::RhiDevice &device, rhi::Format color_format,
                                             rhi::Format depth_format, u32 samples) {
  if (!vertex_shader_ || !fragment_shader_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "ForwardPbrPass::RecreateForFormat: pass shaders are not initialized",
    });
  }
  if (color_format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "ForwardPbrPass::RecreateForFormat: color_format must be valid",
    });
  }
  if (opaque_cull_back_ && opaque_double_sided_ && transparent_cull_back_ &&
      transparent_double_sided_ && additive_cull_back_ && additive_double_sided_ &&
      color_format_ == color_format && depth_format_ == depth_format && samples_ == samples) {
    return {};
  }

  const std::array<rhi::Format, 1> color_formats = {color_format};

  const bool has_depth = (depth_format != rhi::Format::UNKNOWN);

  VoidResult built{};
  enum class BlendKind : u8 { Opaque, AlphaBlend, Additive };
  auto make_variant = [&](rhi::CullMode cull_mode, BlendKind blend, bool prepass_ro,
                          std::string_view debug_name) -> rhi::PipelineHandle {
    const bool is_blended = (blend != BlendKind::Opaque);
    const bool use_opaque_fs = prepass_ro && static_cast<bool>(opaque_fragment_shader_);
    rhi::GraphicsPipelineDesc pdesc{};
    pdesc.vertex = vertex_shader_;
    pdesc.fragment = use_opaque_fs ? opaque_fragment_shader_ : fragment_shader_;
    pdesc.vertex_entry = "vertexMain";
    pdesc.fragment_entry = use_opaque_fs ? "fragmentMainOpaque" : "fragmentMain";
    pdesc.color_formats = color_formats;
    pdesc.depth_format = depth_format;
    pdesc.samples = samples;
    pdesc.rasterizer.cull_mode = cull_mode;
    pdesc.front_face = rhi::FrontFace::CounterClockwise;
    pdesc.depth_stencil.depth_enable = has_depth;
    pdesc.depth_stencil.depth_write_mask = has_depth && !is_blended && !prepass_ro;
    pdesc.depth_stencil.depth_func =
        (has_depth && prepass_ro) ? rhi::ComparisonFunc::EQUAL : kDepthCompareEqualOk;
    if (is_blended) {
      auto &rt = pdesc.blend.render_target[0];
      rt.blend_enable = true;
      rt.src_blend = rhi::BlendFactor::SRC_ALPHA;
      rt.dst_blend =
          (blend == BlendKind::Additive) ? rhi::BlendFactor::ONE : rhi::BlendFactor::INV_SRC_ALPHA;
      rt.blend_op = rhi::BlendOp::ADD;
      rt.src_blend_alpha = rhi::BlendFactor::ONE;
      rt.dst_blend_alpha =
          (blend == BlendKind::Additive) ? rhi::BlendFactor::ONE : rhi::BlendFactor::INV_SRC_ALPHA;
      rt.blend_op_alpha = rhi::BlendOp::ADD;
      rt.render_target_write_mask = 0xFu;
    }
    pdesc.debug_name = debug_name;
    auto created = device.CreateGraphicsPipeline(pdesc);
    if (!created) {
      built = std::unexpected(created.error());
      return {};
    }
    return *created;
  };

  std::array<rhi::PipelineHandle, 9> fresh{
      make_variant(rhi::CullMode::BACK, BlendKind::Opaque, false, "ForwardPbr_OpaqueCullBack"),
      make_variant(rhi::CullMode::NONE, BlendKind::Opaque, false, "ForwardPbr_OpaqueDoubleSided"),
      make_variant(rhi::CullMode::BACK, BlendKind::AlphaBlend, false,
                   "ForwardPbr_TransparentCullBack"),
      make_variant(rhi::CullMode::NONE, BlendKind::AlphaBlend, false,
                   "ForwardPbr_TransparentDoubleSided"),
      make_variant(rhi::CullMode::BACK, BlendKind::Additive, false, "ForwardPbr_AdditiveCullBack"),
      make_variant(rhi::CullMode::NONE, BlendKind::Additive, false,
                   "ForwardPbr_AdditiveDoubleSided"),
      make_variant(rhi::CullMode::BACK, BlendKind::Opaque, true,
                   "ForwardPbr_OpaquePrepassCullBack"),
      make_variant(rhi::CullMode::NONE, BlendKind::Opaque, true,
                   "ForwardPbr_OpaquePrepassDoubleSided")};

  rhi::PipelineHandle opaque_tess{};
  if (device.GetCaps().tessellation_shader && tess_vs_ && tess_hs_ && tess_ds_) {
    const bool use_opaque_fs = static_cast<bool>(opaque_fragment_shader_);
    rhi::GraphicsPipelineDesc tdesc{};
    tdesc.vertex = tess_vs_;
    tdesc.hull = tess_hs_;
    tdesc.domain = tess_ds_;
    tdesc.fragment = use_opaque_fs ? opaque_fragment_shader_ : fragment_shader_;
    tdesc.vertex_entry = "vertexMain";
    tdesc.hull_entry = "hullMain";
    tdesc.domain_entry = "domainMain";
    tdesc.fragment_entry = use_opaque_fs ? "fragmentMainOpaque" : "fragmentMain";
    tdesc.topology = rhi::PrimitiveTopology::PATCHLIST;
    tdesc.patch_control_points = 3u;
    tdesc.color_formats = color_formats;
    tdesc.depth_format = depth_format;
    tdesc.samples = samples;
    tdesc.rasterizer.cull_mode = rhi::CullMode::BACK;
    tdesc.front_face = rhi::FrontFace::CounterClockwise;
    tdesc.depth_stencil.depth_enable = has_depth;
    tdesc.depth_stencil.depth_write_mask = has_depth;
    tdesc.depth_stencil.depth_func = kDepthCompareEqualOk;
    tdesc.debug_name = "ForwardPbr_OpaqueTessellated";
    if (auto tr = device.CreateGraphicsPipeline(tdesc); tr) {
      opaque_tess = *tr;
    } else {
      LOG_WARN(logcat::LogRender3D, "Tessellated pipeline creation failed: {}", tr.error().message);
    }
  }

  if (opaque_tessellated_ && !opaque_tess) {
    built = std::unexpected(Error{ErrorCategory::DeviceFailure,
                                  "ForwardPbrPass: tessellated pipeline creation failed"});
  }
  fresh.back() = opaque_tess;
  /* All or nothing: the old set is replaced only when every new pipeline exists. */
  const std::array<rhi::PipelineHandle *, 9> slots{
      &opaque_cull_back_,         &opaque_double_sided_,         &transparent_cull_back_,
      &transparent_double_sided_, &additive_cull_back_,          &additive_double_sided_,
      &opaque_cull_back_prepass_, &opaque_double_sided_prepass_, &opaque_tessellated_};
  for (std::size_t i = 0u; i < slots.size(); ++i) {
    if (const rhi::PipelineHandle doomed = built ? *slots[i] : fresh[i]; doomed) {
      (void)device.Destroy(doomed);
    }
    if (built) {
      *slots[i] = fresh[i];
    }
  }
  MOSAIC_TRY(built);

  color_format_ = color_format;
  depth_format_ = depth_format;
  samples_ = samples;
  return {};
}

VoidResult ForwardPbrPass::ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                        rhi::ShaderHandle new_shader) {
  if (!new_shader) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "ForwardPbrPass::ReloadShader: new_shader handle must be valid",
    });
  }
  if (stage != rhi::ShaderStage::Vertex && stage != rhi::ShaderStage::Fragment) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "ForwardPbrPass::ReloadShader: stage must be Vertex or Fragment",
    });
  }

  rhi::ShaderHandle &slot = (stage == rhi::ShaderStage::Vertex) ? vertex_shader_ : fragment_shader_;
  const rhi::ShaderHandle old_shader = slot;
  const rhi::Format prev_color = color_format_;
  const rhi::Format prev_depth = depth_format_;

  const rhi::ShaderHandle old_opaque = opaque_fragment_shader_;
  slot = new_shader;
  /* The early-Z module is another build of the fragment source; drop it with the old one. */
  if (stage == rhi::ShaderStage::Fragment) {
    opaque_fragment_shader_ = {};
  }
  if (prev_color != rhi::Format::UNKNOWN) {
    color_format_ = rhi::Format::UNKNOWN;
    if (auto r = RecreateForFormat(device, prev_color, prev_depth, samples_); !r) {
      slot = old_shader;
      opaque_fragment_shader_ = old_opaque;
      color_format_ = prev_color;
      return std::unexpected(r.error());
    }
  }

  if (old_shader) {
    (void)device.Destroy(old_shader);
  }
  if (old_opaque && old_opaque != opaque_fragment_shader_) {
    (void)device.Destroy(old_opaque);
  }
  return {};
}

void ForwardPbrPass::SetCustomPipeline(rhi::PipelineHandle pipeline) noexcept {
  custom_pipeline_ = pipeline;
}

bool ForwardPbrPass::HasPipelines() const noexcept {
  if (custom_pipeline_) {
    return true;
  }
  return static_cast<bool>(opaque_cull_back_) && static_cast<bool>(opaque_double_sided_) &&
         static_cast<bool>(transparent_cull_back_) &&
         static_cast<bool>(transparent_double_sided_) && static_cast<bool>(additive_cull_back_) &&
         static_cast<bool>(additive_double_sided_);
}

GpuScene::FrameStats ForwardPbrPass::Record(rhi::CommandEncoder &enc, const GpuScene &scene,
                                            u32 frame_ubo_slot, const glm::vec3 &cam_pos,
                                            f32 fovy_rad, u32 layer_mask,
                                            ForwardPbrInput::DrawSubset subset) const {
  GpuScene::FrameStats stats{};
  const auto &queue = scene.Queue();
  const auto &instanced = scene.InstancedBatches();
  if (!HasPipelines() || (queue.empty() && instanced.empty())) {
    return stats;
  }

  opaque_draws_.clear();
  transparent_draws_.clear();
  if (opaque_draws_.capacity() < queue.size()) {
    opaque_draws_.reserve(queue.size());
  }

  auto select_variant = [](const GpuMaterial *mat) noexcept -> PipelineVariant {
    const bool is_double_sided = (mat != nullptr && mat->double_sided);
    if (mat != nullptr && mat->blend_mode == gfx::MaterialBlendMode::Additive) {
      return is_double_sided ? PipelineVariant::AdditiveDoubleSided
                             : PipelineVariant::AdditiveCullBack;
    }
    if (mat != nullptr && mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend) {
      return is_double_sided ? PipelineVariant::TransparentDoubleSided
                             : PipelineVariant::TransparentCullBack;
    }
    return is_double_sided ? PipelineVariant::OpaqueDoubleSided : PipelineVariant::OpaqueCullBack;
  };

  for (u32 obj_idx = 0u; obj_idx < static_cast<u32>(queue.size()); ++obj_idx) {
    const RenderObject &obj = queue[obj_idx];
    if ((obj.layer_mask & layer_mask) == 0u) {
      continue;
    }
    ++stats.submitted_objects;

    const MeshHandle mesh_handle = SelectLodMesh(obj, scene, cam_pos, fovy_rad);
    const GpuMesh *mesh = scene.GetMesh(mesh_handle);
    if (mesh == nullptr || !mesh->vertex_buffer || !mesh->index_buffer || mesh->index_count == 0u) {
      continue;
    }

    const GpuMaterial *mat = scene.GetMaterial(obj.material);
    const PipelineVariant variant = select_variant(mat);

    DrawItem item{};
    item.object_index = obj_idx;
    item.mesh_handle = mesh_handle;
    item.material = obj.material;
    item.mesh = mesh;
    item.custom_pipeline = (mat != nullptr) ? mat->custom_pipeline : rhi::PipelineHandle{};
    item.variant = variant;

    const glm::vec3 delta = glm::vec3(obj.model[3]) - cam_pos;
    item.dist_sq = glm::dot(delta, delta);
    if (variant == PipelineVariant::TransparentCullBack ||
        variant == PipelineVariant::TransparentDoubleSided ||
        variant == PipelineVariant::AdditiveCullBack ||
        variant == PipelineVariant::AdditiveDoubleSided) {
      transparent_draws_.push_back(item);
    } else {
      opaque_draws_.push_back(item);
    }
  }

  std::sort(opaque_draws_.begin(), opaque_draws_.end(),
            [](const DrawItem &a, const DrawItem &b) noexcept {
              if (a.custom_pipeline.Bits() != b.custom_pipeline.Bits()) {
                return a.custom_pipeline.Bits() < b.custom_pipeline.Bits();
              }
              if (a.variant != b.variant) {
                return static_cast<u8>(a.variant) < static_cast<u8>(b.variant);
              }
              /* Quantized 4m depth buckets draw near facades before far rooms for Early-Z. */
              const u32 bucket_a = static_cast<u32>(a.dist_sq * 0.0625f);
              const u32 bucket_b = static_cast<u32>(b.dist_sq * 0.0625f);
              if (bucket_a != bucket_b) {
                return bucket_a < bucket_b;
              }
              if (a.mesh_handle.index != b.mesh_handle.index) {
                return a.mesh_handle.index < b.mesh_handle.index;
              }
              if (a.material.index != b.material.index) {
                return a.material.index < b.material.index;
              }
              return a.object_index < b.object_index;
            });

  std::sort(transparent_draws_.begin(), transparent_draws_.end(),
            [](const DrawItem &a, const DrawItem &b) noexcept {
              if (a.dist_sq != b.dist_sq) {
                return a.dist_sq > b.dist_sq;
              }
              return a.object_index < b.object_index;
            });

  auto resolve_pipeline = [&](const DrawItem &item) noexcept -> rhi::PipelineHandle {
    if (item.custom_pipeline) {
      return item.custom_pipeline;
    }
    if (custom_pipeline_) {
      return custom_pipeline_;
    }
    switch (item.variant) {
    case PipelineVariant::OpaqueCullBack:
      return opaque_cull_back_;
    case PipelineVariant::OpaqueDoubleSided:
      return opaque_double_sided_;
    case PipelineVariant::TransparentCullBack:
      return transparent_cull_back_;
    case PipelineVariant::TransparentDoubleSided:
      return transparent_double_sided_;
    case PipelineVariant::AdditiveCullBack:
      return additive_cull_back_;
    case PipelineVariant::AdditiveDoubleSided:
      return additive_double_sided_;
    }
    return opaque_cull_back_;
  };

  rhi::PipelineHandle bound_pipeline{};
  rhi::BufferHandle bound_vb{};
  rhi::BufferHandle bound_ib{};
  ForwardDrawPush last_pc{};
  bool has_last_pc = false;

  auto emit_draws = [&](const std::vector<DrawItem> &items) {
    for (const DrawItem &item : items) {
      const RenderObject &obj = queue[item.object_index];
      const GpuMesh *mesh = item.mesh;
      if (mesh == nullptr) {
        continue;
      }

      const rhi::PipelineHandle target_pipeline = resolve_pipeline(item);
      if (target_pipeline != bound_pipeline) {
        if (!enc.BindPipeline(target_pipeline)) {
          bound_pipeline = rhi::PipelineHandle{};
          continue;
        }
        bound_pipeline = target_pipeline;
      }

      if (mesh->vertex_buffer != bound_vb) {
        (void)enc.UseResource(mesh->vertex_buffer);
        bound_vb = mesh->vertex_buffer;
      }
      if (mesh->index_buffer != bound_ib) {
        if (!enc.BindIndexBuffer(mesh->index_buffer, rhi::IndexFormat::UINT32, 0u)) {
          bound_ib = rhi::BufferHandle{};
          continue;
        }
        bound_ib = mesh->index_buffer;
      }

      const GpuMaterial *mat = scene.GetMaterial(item.material);
      const ForwardDrawPush pc =
          BuildForwardDrawPush(obj, mat, frame_ubo_slot, mesh->vertex_buffer_slot);
      if (!has_last_pc || std::memcmp(&pc, &last_pc, sizeof(ForwardDrawPush)) != 0) {
        if (!gfx::PushConstants(enc, pc)) {
          has_last_pc = false;
          continue;
        }
        last_pc = pc;
        has_last_pc = true;
      }
      if (!enc.DrawIndexed(mesh->index_count, 1u, mesh->first_index, mesh->vertex_offset, 0u)) {
        continue;
      }

      ++stats.draw_calls;
      stats.triangles += mesh->index_count / 3u;
    }
  };

  if (subset != ForwardPbrInput::DrawSubset::TransparentOnly) {
    emit_draws(opaque_draws_);
  }
  if (subset != ForwardPbrInput::DrawSubset::OpaqueOnly) {
    emit_draws(transparent_draws_);
  }

  /* CPU fallback for instanced batches when GPU culling is not active. */
  for (const InstancedBatch &batch : instanced) {
    if ((batch.layer_mask & layer_mask) == 0u || batch.transforms.empty()) {
      continue;
    }
    const GpuMesh *mesh = scene.GetMesh(batch.mesh);
    if (mesh == nullptr || !mesh->vertex_buffer || !mesh->index_buffer || mesh->index_count == 0u) {
      continue;
    }
    const GpuMaterial *mat = scene.GetMaterial(batch.material);
    const PipelineVariant variant = select_variant(mat);
    const bool is_trans = (variant == PipelineVariant::TransparentCullBack ||
                           variant == PipelineVariant::TransparentDoubleSided ||
                           variant == PipelineVariant::AdditiveCullBack ||
                           variant == PipelineVariant::AdditiveDoubleSided);
    if ((is_trans && subset == ForwardPbrInput::DrawSubset::OpaqueOnly) ||
        (!is_trans && subset == ForwardPbrInput::DrawSubset::TransparentOnly)) {
      continue;
    }
    DrawItem tmp{};
    tmp.custom_pipeline = (mat != nullptr) ? mat->custom_pipeline : rhi::PipelineHandle{};
    tmp.variant = variant;
    const rhi::PipelineHandle target_pipeline = resolve_pipeline(tmp);
    if (target_pipeline != bound_pipeline) {
      if (!enc.BindPipeline(target_pipeline)) {
        bound_pipeline = rhi::PipelineHandle{};
        continue;
      }
      bound_pipeline = target_pipeline;
    }
    if (mesh->vertex_buffer != bound_vb) {
      (void)enc.UseResource(mesh->vertex_buffer);
      bound_vb = mesh->vertex_buffer;
    }
    if (mesh->index_buffer != bound_ib) {
      if (!enc.BindIndexBuffer(mesh->index_buffer, rhi::IndexFormat::UINT32, 0u)) {
        bound_ib = rhi::BufferHandle{};
        continue;
      }
      bound_ib = mesh->index_buffer;
    }
    RenderObject stub{};
    stub.mesh = batch.mesh;
    stub.material = batch.material;
    for (const glm::mat4 &xform : batch.transforms) {
      ++stats.submitted_objects;
      stub.model = xform;
      const ForwardDrawPush pc =
          BuildForwardDrawPush(stub, mat, frame_ubo_slot, mesh->vertex_buffer_slot);
      if (!has_last_pc || std::memcmp(&pc, &last_pc, sizeof(ForwardDrawPush)) != 0) {
        if (!gfx::PushConstants(enc, pc)) {
          has_last_pc = false;
          continue;
        }
        last_pc = pc;
        has_last_pc = true;
      }
      if (enc.DrawIndexed(mesh->index_count, 1u, mesh->first_index, mesh->vertex_offset, 0u)) {
        ++stats.draw_calls;
        stats.triangles += mesh->index_count / 3u;
      }
    }
  }
  return stats;
}

GpuScene::FrameStats ForwardPbrPass::RecordGpuDriven(rhi::CommandEncoder &enc,
                                                     const GpuCullPass &cull_pass,
                                                     u32 frame_ubo_slot,
                                                     bool depth_prepass_active,
                                                     ForwardPbrInput::DrawSubset subset) const {
  GpuScene::FrameStats stats{};
  const rhi::BufferHandle indirect_buf = cull_pass.IndirectBuffer();
  const rhi::BufferHandle count_buf = cull_pass.DrawCountBuffer();
  const rhi::BufferHandle objects_buf = cull_pass.ObjectsBuffer();
  const u32 objects_slot = cull_pass.ObjectsBindlessSlot();
  const rhi::BufferHandle instances_buf = cull_pass.InstancesBuffer();
  const u32 instances_slot = cull_pass.InstancesBindlessSlot();
  const u32 indirect_stride = cull_pass.IndirectStride();

  if (!HasPipelines() || !indirect_buf || !count_buf || !objects_buf || objects_slot == 0u ||
      indirect_stride == 0u || !cull_pass.HasCompactedDraws()) {
    return stats;
  }

  (void)enc.UseResource(indirect_buf);
  (void)enc.UseResource(count_buf);
  (void)enc.UseResource(objects_buf);
  if (instances_buf) {
    (void)enc.UseResource(instances_buf);
  }

  auto resolve_bucket_pipeline = [&](const GpuDrawBucket &b) noexcept -> rhi::PipelineHandle {
    if (b.custom_pipeline) {
      return b.custom_pipeline;
    }
    if (custom_pipeline_) {
      return custom_pipeline_;
    }
    switch (b.pipeline_variant) {
    case 0u:
      return (depth_prepass_active && opaque_cull_back_prepass_) ? opaque_cull_back_prepass_
                                                                 : opaque_cull_back_;
    case 1u:
      return (depth_prepass_active && opaque_double_sided_prepass_) ? opaque_double_sided_prepass_
                                                                    : opaque_double_sided_;
    case 2u:
      return transparent_cull_back_;
    case 3u:
      return transparent_double_sided_;
    case 4u:
      return opaque_tessellated_ ? opaque_tessellated_ : opaque_cull_back_;
    case 5u:
      return additive_cull_back_;
    case 6u:
      return additive_double_sided_;
    default:
      return opaque_cull_back_;
    }
  };

  ForwardDrawPush gpu_pc{};
  gpu_pc.slots0 = glm::uvec4(frame_ubo_slot, objects_slot, instances_slot, 0u);
  gpu_pc.slots1 = glm::uvec4(0u, kForwardFlagGpuDriven, 0u, 0u);

  rhi::PipelineHandle bound_pipeline{};
  rhi::BufferHandle bound_vb{};
  rhi::BufferHandle bound_ib{};
  bool pushed_gpu_pc = false;
  u32 pushed_vb_slot = 0u;

  auto emit_buckets = [&](const std::vector<GpuDrawBucket> &buckets) {
    for (const GpuDrawBucket &b : buckets) {
      if (b.max_draws == 0u || !b.vertex_buffer || !b.index_buffer) {
        continue;
      }
      stats.submitted_objects += b.max_draws;

      const rhi::PipelineHandle target_pipe = resolve_bucket_pipeline(b);
      if (target_pipe != bound_pipeline) {
        if (!enc.BindPipeline(target_pipe)) {
          bound_pipeline = rhi::PipelineHandle{};
          continue;
        }
        bound_pipeline = target_pipe;
        pushed_gpu_pc = false;
      }
      if (!pushed_gpu_pc || b.vertex_buffer_slot != pushed_vb_slot) {
        gpu_pc.slots0.w = b.vertex_buffer_slot;
        if (!gfx::PushConstants(enc, gpu_pc)) {
          continue;
        }
        pushed_gpu_pc = true;
        pushed_vb_slot = b.vertex_buffer_slot;
      }
      if (b.vertex_buffer != bound_vb) {
        (void)enc.UseResource(b.vertex_buffer);
        bound_vb = b.vertex_buffer;
      }
      if (b.index_buffer != bound_ib) {
        if (!enc.BindIndexBuffer(b.index_buffer, rhi::IndexFormat::UINT32, 0u)) {
          bound_ib = rhi::BufferHandle{};
          continue;
        }
        bound_ib = b.index_buffer;
      }

      const u64 ind_offset = static_cast<u64>(b.indirect_base) * static_cast<u64>(indirect_stride);
      const u64 cnt_offset = static_cast<u64>(b.draw_count_index) * sizeof(u32);
      if (enc.DrawIndexedIndirectCount(indirect_buf, ind_offset, count_buf, cnt_offset, b.max_draws,
                                       indirect_stride)) {
        ++stats.draw_calls;
        stats.triangles += static_cast<u32>(
            (b.total_indices > 0ull) ? (b.total_indices / 3ull)
                                     : (static_cast<u64>(b.index_count / 3u) * b.max_draws));
      }
    }
  };

  if (subset != ForwardPbrInput::DrawSubset::TransparentOnly) {
    emit_buckets(cull_pass.OpaqueBuckets());
  }
  if (subset != ForwardPbrInput::DrawSubset::OpaqueOnly) {
    emit_buckets(cull_pass.TransparentBuckets());
  }
  return stats;
}

void ForwardPbrPass::Release(rhi::RhiDevice &device) noexcept {
  gfx::DestroyHandle(device, opaque_cull_back_);
  gfx::DestroyHandle(device, opaque_double_sided_);
  gfx::DestroyHandle(device, opaque_cull_back_prepass_);
  gfx::DestroyHandle(device, opaque_double_sided_prepass_);
  gfx::DestroyHandle(device, transparent_cull_back_);
  gfx::DestroyHandle(device, transparent_double_sided_);
  gfx::DestroyHandle(device, additive_cull_back_);
  gfx::DestroyHandle(device, additive_double_sided_);
  gfx::DestroyHandle(device, vertex_shader_);
  gfx::DestroyHandle(device, fragment_shader_);
  gfx::DestroyHandle(device, opaque_tessellated_);
  gfx::DestroyHandle(device, opaque_fragment_shader_);
  gfx::DestroyHandle(device, tess_vs_);
  gfx::DestroyHandle(device, tess_hs_);
  gfx::DestroyHandle(device, tess_ds_);
  custom_pipeline_ = rhi::PipelineHandle{};
  color_format_ = rhi::Format::UNKNOWN;
  depth_format_ = rhi::Format::UNKNOWN;
  opaque_draws_.clear();
  transparent_draws_.clear();
  device_ = nullptr;
}

void ForwardPbrPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

gfx::GraphHandle ForwardPbrPass::AddToGraph(gfx::FrameBuilder &frame,
                                            const ForwardPbrInput &input) {
  if (frame.IsSkipped() || !IsValid() || input.scene == nullptr || !input.color_target.IsValid() ||
      !input.depth_target.IsValid()) {
    return {};
  }
  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (input.cull_indirect.IsValid()) {
    pass.ReadBuffer(input.cull_indirect, rhi::PipelineStage::VertexShader);
  }
  if (input.light_grid.IsValid()) {
    pass.ReadBuffer(input.light_grid, rhi::PipelineStage::FragmentShader);
  }
  if (input.shadow_map.IsValid()) {
    pass.Read(input.shadow_map, rhi::ImageLayout::ShaderReadOnly,
              rhi::PipelineStage::FragmentShader);
  }
  if (input.ambient_occlusion.IsValid()) {
    pass.Read(input.ambient_occlusion, rhi::ImageLayout::ShaderReadOnly,
              rhi::PipelineStage::FragmentShader);
  }
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  for (const gfx::GraphHandle extra : input.extra_reads) {
    if (extra.IsValid()) {
      pass.Read(extra, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader);
    }
  }
  const bool use_msaa = input.msaa_color_target.IsValid() && input.msaa_depth_target.IsValid();
  pass.Write(input.color_target, rhi::ImageLayout::ColorAttachment,
             rhi::PipelineStage::ColorOutput);
  if (use_msaa) {
    /* depth_target receives the sample-zero resolve, so passes that load it afterwards (sky, debug
     * draw) see this frame's depth. Vulkan writes resolves, depth included, at color output. */
    pass.Write(input.depth_target, rhi::ImageLayout::DepthStencilAttachment,
               rhi::PipelineStage::DepthStencil | rhi::PipelineStage::ColorOutput,
               rhi::AccessFlags::DepthStencilWrite | rhi::AccessFlags::ColorWrite);
    pass.Write(input.msaa_color_target, rhi::ImageLayout::ColorAttachment,
               rhi::PipelineStage::ColorOutput);
    pass.Write(input.msaa_depth_target, rhi::ImageLayout::DepthStencilAttachment,
               rhi::PipelineStage::DepthStencil);
  } else {
    pass.Write(input.depth_target, rhi::ImageLayout::DepthStencilAttachment,
               rhi::PipelineStage::DepthStencil);
  }

  pass.Execute([this, input, use_msaa](gfx::RenderPassCtx &ctx) -> VoidResult {
    const rhi::TextureHandle color_tex = ctx.Texture(input.color_target);
    const rhi::TextureHandle depth_tex = ctx.Texture(input.depth_target);
    const rhi::Format color_fmt = ctx.TextureFormat(input.color_target);
    const rhi::Format depth_fmt = ctx.TextureFormat(input.depth_target);
    const u32 samples = use_msaa ? 4u : 1u;
    if (color_fmt != rhi::Format::UNKNOWN && depth_fmt != rhi::Format::UNKNOWN) {
      if (auto r = RecreateForFormat(ctx.device, color_fmt, depth_fmt, samples); !r) {
        return r;
      }
    }

    gfx::ScopedGpuTimestamp ts(ctx.encoder, "Main3D", ctx.gpu_profiler_enabled);

    rhi::RenderingAttachment color_att{};
    color_att.texture = use_msaa ? ctx.Texture(input.msaa_color_target) : color_tex;
    color_att.layout = rhi::ImageLayout::ColorAttachment;
    color_att.load =
        (!use_msaa && input.load_existing_color) ? rhi::LoadOp::LOAD : rhi::LoadOp::CLEAR;
    color_att.store = use_msaa ? rhi::StoreOp::DONT_CARE : rhi::StoreOp::STORE;
    color_att.clear_color = input.clear_color;
    if (use_msaa) {
      color_att.resolve_texture = color_tex;
      color_att.resolve_layout = rhi::ImageLayout::ColorAttachment;
    }

    rhi::RenderingAttachment depth_att{};
    depth_att.texture = use_msaa ? ctx.Texture(input.msaa_depth_target) : depth_tex;
    depth_att.layout = rhi::ImageLayout::DepthStencilAttachment;
    depth_att.load =
        (!use_msaa && input.load_existing_depth) ? rhi::LoadOp::LOAD : rhi::LoadOp::CLEAR;
    depth_att.store = use_msaa ? rhi::StoreOp::DONT_CARE : rhi::StoreOp::STORE;
    depth_att.clear_depth = kDepthClearFar;
    if (use_msaa) {
      depth_att.resolve_texture = depth_tex;
      depth_att.resolve_layout = rhi::ImageLayout::DepthStencilAttachment;
    }

    const std::array<rhi::RenderingAttachment, 1> colors = {color_att};
    if (auto r = ctx.encoder.BeginRendering({.width = ctx.width,
                                             .height = ctx.height,
                                             .colors = colors,
                                             .depth_stencil = &depth_att});
        !r) {
      return r;
    }
    (void)ctx.encoder.SetViewport(
        {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height), 0.0f, 1.0f});
    (void)ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height});
    const u32 ubo_slot = input.frame_ubo.slot;
    if (input.frame_ubo.handle) {
      (void)ctx.encoder.UseResource(input.frame_ubo.handle);
    }
    if (input.ambient_occlusion.IsValid()) {
      if (const rhi::TextureHandle ao_tex = ctx.Texture(input.ambient_occlusion); ao_tex) {
        (void)ctx.encoder.UseResource(ao_tex);
      }
    }
    for (const rhi::TextureHandle t : {input.ibl.environment, input.ibl.brdf_lut}) {
      if (t) {
        (void)ctx.encoder.UseResource(t);
      }
    }
    if (input.ibl.sampler) {
      (void)ctx.encoder.UseResource(input.ibl.sampler);
    }

    GpuScene::FrameStats stats{};
    if (input.cull_pass != nullptr && input.cull_indirect.IsValid()) {
      stats = RecordGpuDriven(ctx.encoder, *input.cull_pass, ubo_slot,
                              input.depth_prepass_active && !use_msaa, input.subset);
    } else {
      stats = Record(ctx.encoder, *input.scene, ubo_slot, input.camera_pos, input.fovy_rad,
                     input.layer_mask, input.subset);
    }
    if (input.out_stats != nullptr) {
      *input.out_stats = stats;
    }
    return ctx.encoder.EndRendering();
  });
  return input.color_target;
}

} /* namespace mosaic::gfx_3d */
