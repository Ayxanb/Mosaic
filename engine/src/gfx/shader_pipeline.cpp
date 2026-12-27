#include <mosaic/gfx/shader_pipeline.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/gfx/pass.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "gfx_log.hpp"

namespace mosaic::gfx {

namespace {

void ApplyBlendTarget(rhi::BlendState::RenderTargetBlend &rt, bool alpha_blend,
                      bool additive) noexcept {
  rt.render_target_write_mask = 0xFu;
  if (additive) {
    rt.blend_enable = true;
    rt.src_blend = rhi::BlendFactor::ONE;
    rt.dst_blend = rhi::BlendFactor::ONE;
    rt.blend_op = rhi::BlendOp::ADD;
    rt.src_blend_alpha = rhi::BlendFactor::ONE;
    rt.dst_blend_alpha = rhi::BlendFactor::ONE;
    rt.blend_op_alpha = rhi::BlendOp::ADD;
  } else if (alpha_blend) {
    rt.blend_enable = true;
    rt.src_blend = rhi::BlendFactor::SRC_ALPHA;
    rt.dst_blend = rhi::BlendFactor::INV_SRC_ALPHA;
    rt.blend_op = rhi::BlendOp::ADD;
    rt.src_blend_alpha = rhi::BlendFactor::ONE;
    rt.dst_blend_alpha = rhi::BlendFactor::INV_SRC_ALPHA;
    rt.blend_op_alpha = rhi::BlendOp::ADD;
  }
}

void DestroyShaders(rhi::RhiDevice &device, rhi::ShaderHandle vs, rhi::ShaderHandle fs,
                    rhi::ShaderHandle cs) noexcept {
  DestroyHandle(device, vs);
  DestroyHandle(device, fs);
  DestroyHandle(device, cs);
}

[[nodiscard]] std::string MemberString(JsonView object, std::string_view key) {
  if (const auto member = object.Find(key)) {
    if (const auto text = member->AsString()) {
      return std::string(*text);
    }
  }
  return {};
}

/* Checks one reflected block against the declared C++ size. */
[[nodiscard]] VoidResult CheckBlock(JsonView block, u32 cpp_bytes, std::string_view what,
                                    std::string_view path) {
  const auto member = block.Find("size");
  const auto size = member ? member->AsU64() : Result<u64>{0u};
  if (!member || !size) {
    return std::unexpected(Error{ErrorCategory::ParseFailure,
                                 "Shader sidecar reports no size for " + std::string(what) +
                                     " (recook the shader): " + std::string(path)});
  }
  if (cpp_bytes < *size || cpp_bytes > (*size + 15u) / 16u * 16u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "Shader " + std::string(what) + " is " + std::to_string(*size) +
            " bytes but the C++ struct is " + std::to_string(cpp_bytes) + ": " + std::string(path),
    });
  }
  return {};
}

/* Checks the push-constant block of one stage. A stage without a block, and a shader shipped
 * without a sidecar, pass. */
[[nodiscard]] VoidResult CheckStagePushBlock(const Assets &assets, std::string_view path,
                                             u32 cpp_bytes) {
  const std::string sidecar_path = std::string(path) + ".json";
  const auto present = assets.Exists(sidecar_path);
  if (!present) {
    return std::unexpected(present.error());
  }
  if (!*present) {
    return {};
  }
  const auto text = assets.ReadText(sidecar_path);
  if (!text) {
    return std::unexpected(text.error());
  }
  const auto sidecar = JsonValue::Parse(*text);
  const auto pushes = sidecar ? sidecar->Find("push_constants") : std::nullopt;
  if (!pushes || !pushes->IsArray()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "Malformed shader sidecar: " + sidecar_path});
  }
  for (u64 i = 0u; i < pushes->Size(); ++i) {
    MOSAIC_TRY(CheckBlock(pushes->At(i), cpp_bytes, "push-constant block", path));
  }
  return {};
}

[[nodiscard]] VoidResult ValidateReloadSidecar(const std::string &spv_path,
                                               const ShaderBlockSizes &expected) {
  if (spv_path.empty() || (expected.push_constants == 0u && expected.uniform_blocks.empty())) {
    return {};
  }
  const std::string sidecar_path = spv_path + ".json";
  std::string text;
  if (!platform::fs::ReadTextFile(sidecar_path, &text)) {
    return {};
  }
  const auto sidecar = JsonValue::Parse(text);
  const auto pushes = sidecar ? sidecar->Find("push_constants") : std::nullopt;
  const auto bindings = sidecar ? sidecar->Find("bindings") : std::nullopt;
  if (!pushes || !pushes->IsArray() || !bindings || !bindings->IsArray()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "Malformed shader sidecar: " + sidecar_path});
  }
  if (expected.push_constants != 0u) {
    for (u64 i = 0u; i < pushes->Size(); ++i) {
      MOSAIC_TRY(
          CheckBlock(pushes->At(i), expected.push_constants, "push-constant block", spv_path));
    }
  }
  for (u64 i = 0u; i < bindings->Size(); ++i) {
    const JsonView binding = bindings->At(i);
    const std::string sc = MemberString(binding, "storage_class");
    if (sc != "Uniform" && sc != "StorageBuffer") {
      continue;
    }
    const std::string type_name = MemberString(binding, "type_name");
    for (const auto &ub : expected.uniform_blocks) {
      if (ub.type_name == type_name) {
        MOSAIC_TRY(CheckBlock(binding, ub.bytes, "uniform/storage block " + type_name, spv_path));
      }
    }
  }
  return {};
}

} /* namespace */

VoidResult ValidateShaderBlockSizes(const Assets &assets,
                                    std::span<const std::string_view> spv_paths,
                                    const ShaderBlockSizes &expected) {
  if (expected.push_constants == 0u && expected.uniform_blocks.empty()) {
    return {};
  }

  bool saw_push = false;
  std::vector<bool> saw_uniform(expected.uniform_blocks.size(), false);
  for (const std::string_view path : spv_paths) {
    const std::string sidecar_path = std::string(path) + ".json";
    const auto text = assets.ReadText(sidecar_path);
    if (!text) {
      return std::unexpected(text.error());
    }
    const auto sidecar = JsonValue::Parse(*text);
    if (!sidecar) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "Malformed shader sidecar: " + sidecar_path});
    }
    const auto pushes = sidecar->Find("push_constants");
    const auto bindings = sidecar->Find("bindings");
    if (!pushes || !pushes->IsArray() || !bindings || !bindings->IsArray()) {
      return std::unexpected(Error{ErrorCategory::ParseFailure,
                                   "Shader sidecar lacks reflection arrays: " + sidecar_path});
    }

    if (expected.push_constants != 0u) {
      for (u64 i = 0u; i < pushes->Size(); ++i) {
        MOSAIC_TRY(CheckBlock(pushes->At(i), expected.push_constants, "push-constant block", path));
        saw_push = true;
      }
    }
    for (u64 i = 0u; i < bindings->Size(); ++i) {
      const JsonView binding = bindings->At(i);
      const std::string sc = MemberString(binding, "storage_class");
      if (sc != "Uniform" && sc != "StorageBuffer") {
        continue;
      }
      const std::string type_name = MemberString(binding, "type_name");
      for (std::size_t u = 0u; u < expected.uniform_blocks.size(); ++u) {
        if (expected.uniform_blocks[u].type_name == type_name) {
          MOSAIC_TRY(CheckBlock(binding, expected.uniform_blocks[u].bytes,
                                "uniform/storage block " + type_name, path));
          saw_uniform[u] = true;
        }
      }
    }
  }

  if (expected.push_constants != 0u && !saw_push) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "No shader stage declares the expected push-constant block"});
  }
  for (std::size_t u = 0u; u < saw_uniform.size(); ++u) {
    if (!saw_uniform[u]) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument,
                "No shader stage declares uniform block " + expected.uniform_blocks[u].type_name});
    }
  }
  return {};
}

Result<rhi::ShaderHandle> LoadShaderModule(rhi::RhiDevice &device, const Assets *assets,
                                           std::string_view path, rhi::ShaderStage stage,
                                           u32 push_constant_bytes) {
  if (path.empty()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "LoadShaderModule: empty shader path"});
  }
  if (assets != nullptr && push_constant_bytes != 0u) {
    if (auto size_ok = CheckStagePushBlock(*assets, path, push_constant_bytes); !size_ok) {
      LOG_ERROR(logcat::LogRender, "{}", size_ok.error().message);
      return std::unexpected(size_ok.error());
    }
  }

  std::vector<std::byte> bytes;
  if (assets != nullptr) {
    auto asset_bytes = assets->ReadBytes(path);
    if (!asset_bytes) {
      return std::unexpected(asset_bytes.error());
    }
    const auto view = std::as_bytes(std::span{*asset_bytes});
    bytes.assign(view.begin(), view.end());
  } else if (auto read = platform::fs::ReadFile(path, &bytes); !read) {
    return std::unexpected(read.error());
  }
  if (bytes.empty() || (bytes.size() % sizeof(u32)) != 0u) {
    return std::unexpected(Error{
        ErrorCategory::ParseFailure,
        "LoadShaderModule: SPIR-V payload is empty or not 4-byte aligned: " + std::string(path),
    });
  }
  std::vector<u32> words(bytes.size() / sizeof(u32));
  std::memcpy(words.data(), bytes.data(), bytes.size());

  if (words[0] != gfx::kSpirvMagic) {
    return std::unexpected(Error{
        ErrorCategory::ParseFailure,
        "LoadShaderModule: invalid SPIR-V magic header: " + std::string(path),
    });
  }

  rhi::ShaderDesc sdesc{};
  sdesc.stage = stage;
  sdesc.bytecode = std::as_bytes(std::span<const u32>{words});
  return device.CreateShader(sdesc);
}

ShaderPipeline::ShaderPipeline(ShaderPipeline &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), kind_(std::exchange(other.kind_, Kind::None)),
      material_desc_(std::move(other.material_desc_)),
      fullscreen_desc_(std::move(other.fullscreen_desc_)),
      compute_desc_(std::move(other.compute_desc_)), vs_(std::exchange(other.vs_, {})),
      fs_(std::exchange(other.fs_, {})), cs_(std::exchange(other.cs_, {})),
      pipeline_(std::exchange(other.pipeline_, {})), self_(std::move(other.self_)),
      subscriptions_(std::move(other.subscriptions_)) {
  if (self_) {
    *self_ = this;
  }
}

ShaderPipeline &ShaderPipeline::operator=(ShaderPipeline &&other) noexcept {
  if (this != &other) {
    if (device_ != nullptr) {
      Destroy(*device_);
    }
    device_ = std::exchange(other.device_, nullptr);
    kind_ = std::exchange(other.kind_, Kind::None);
    material_desc_ = std::move(other.material_desc_);
    fullscreen_desc_ = std::move(other.fullscreen_desc_);
    compute_desc_ = std::move(other.compute_desc_);
    vs_ = std::exchange(other.vs_, {});
    fs_ = std::exchange(other.fs_, {});
    cs_ = std::exchange(other.cs_, {});
    pipeline_ = std::exchange(other.pipeline_, {});
    subscriptions_ = std::move(other.subscriptions_);
    self_ = std::move(other.self_);
    if (self_) {
      *self_ = this;
    }
  }
  return *this;
}

Result<rhi::PipelineHandle> ShaderPipeline::BuildPipeline(rhi::RhiDevice &device) const {
  if (kind_ == Kind::Material) {
    rhi::InputLayout layout{};
    layout.stride = sizeof(assets::MeshVertex);
    layout.elements = {
        {.semantic_name = "POSITION", .aligned_offset = 0u, .format = rhi::Format::R32G32B32_FLOAT},
        {.semantic_name = "NORMAL", .aligned_offset = 12u, .format = rhi::Format::R32G32B32_FLOAT},
        {.semantic_name = "TEXCOORD0", .aligned_offset = 24u, .format = rhi::Format::R32G32_FLOAT},
        {.semantic_name = "TANGENT",
         .aligned_offset = 32u,
         .format = rhi::Format::R32G32B32A32_FLOAT},
    };
    const std::array<u32, 1> strides = {sizeof(assets::MeshVertex)};
    const bool has_depth = (material_desc_.depth_format != rhi::Format::UNKNOWN);
    const bool is_alpha = (material_desc_.blend_mode == MaterialBlendMode::AlphaBlend);
    const bool is_add = (material_desc_.blend_mode == MaterialBlendMode::Additive);

    rhi::GraphicsPipelineDesc pdesc{};
    pdesc.vertex = vs_;
    pdesc.fragment = fs_;
    pdesc.vertex_entry = material_desc_.vertex_entry;
    pdesc.fragment_entry = material_desc_.fragment_entry;
    pdesc.color_formats = material_desc_.color_formats;
    pdesc.depth_format = material_desc_.depth_format;
    pdesc.samples = material_desc_.samples;
    pdesc.input_layout = layout;
    pdesc.vertex_binding_strides = strides;
    pdesc.rasterizer.cull_mode = material_desc_.cull_mode;
    pdesc.front_face = material_desc_.front_face;
    pdesc.depth_stencil.depth_enable = has_depth && material_desc_.depth_test;
    pdesc.depth_stencil.depth_write_mask = has_depth && material_desc_.depth_write;
    pdesc.depth_stencil.depth_func = material_desc_.depth_func;
    const size_t rt_count = std::min<size_t>(material_desc_.color_formats.size(), 8u);
    pdesc.blend.independent_blend_enable = rt_count > 1u;
    for (size_t i = 0u; i < rt_count; ++i) {
      ApplyBlendTarget(pdesc.blend.render_target[i], is_alpha, is_add);
    }
    pdesc.debug_name = material_desc_.debug_name;
    return device.CreateGraphicsPipeline(pdesc);
  }

  if (kind_ == Kind::Fullscreen) {
    const std::array<rhi::Format, 1> color_formats = {fullscreen_desc_.color_format};
    rhi::GraphicsPipelineDesc pdesc{};
    pdesc.vertex = vs_;
    pdesc.fragment = fs_;
    pdesc.vertex_entry = fullscreen_desc_.vertex_entry;
    pdesc.fragment_entry = fullscreen_desc_.fragment_entry;
    pdesc.color_formats = color_formats;
    pdesc.samples = fullscreen_desc_.samples;
    pdesc.rasterizer.cull_mode = rhi::CullMode::NONE;
    pdesc.depth_stencil.depth_enable = false;
    pdesc.depth_stencil.depth_write_mask = false;
    ApplyBlendTarget(pdesc.blend.render_target[0],
                     fullscreen_desc_.blend_mode == FullscreenBlendMode::AlphaBlend,
                     fullscreen_desc_.blend_mode == FullscreenBlendMode::Additive);
    pdesc.debug_name = fullscreen_desc_.debug_name;
    return device.CreateGraphicsPipeline(pdesc);
  }

  if (kind_ == Kind::Compute) {
    rhi::ComputePipelineDesc pdesc{};
    pdesc.shader = cs_;
    pdesc.entry = compute_desc_.entry;
    pdesc.debug_name = compute_desc_.debug_name;
    return device.CreateComputePipeline(pdesc);
  }

  return std::unexpected(
      Error{ErrorCategory::InvalidArgument, "ShaderPipeline::BuildPipeline: uninitialized"});
}

ShaderPipeline::~ShaderPipeline() {
  if (device_ != nullptr) {
    Destroy(*device_);
  }
}

Result<ShaderPipeline> ShaderPipeline::CreateMaterial(rhi::RhiDevice &device, const Assets &assets,
                                                      const MaterialPipelineDesc &desc) {
  if (desc.color_formats.empty() || desc.samples == 0u) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "ShaderPipeline::CreateMaterial: invalid color_formats/samples"});
  }
  const std::array<std::string_view, 2> paths = {desc.vertex_spv, desc.fragment_spv};
  MOSAIC_TRY(ValidateShaderBlockSizes(assets, paths, desc.block_sizes));
  auto vs = LoadShaderModule(device, assets, desc.vertex_spv, rhi::ShaderStage::Vertex);
  if (!vs) {
    return std::unexpected(vs.error());
  }
  auto fs = LoadShaderModule(device, assets, desc.fragment_spv, rhi::ShaderStage::Fragment);
  if (!fs) {
    DestroyShaders(device, *vs, {}, {});
    return std::unexpected(fs.error());
  }

  ShaderPipeline out;
  out.device_ = &device;
  out.kind_ = Kind::Material;
  out.material_desc_ = desc;
  out.vs_ = *vs;
  out.fs_ = *fs;
  MOSAIC_TRY_ASSIGN(out.pipeline_, out.BuildPipeline(device));
  return out;
}

Result<ShaderPipeline> ShaderPipeline::CreateFullscreen(rhi::RhiDevice &device,
                                                        const Assets &assets,
                                                        const FullscreenPipelineDesc &desc) {
  if (desc.color_format == rhi::Format::UNKNOWN || desc.samples == 0u) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "ShaderPipeline::CreateFullscreen: invalid color_format/samples"});
  }
  const std::array<std::string_view, 2> paths = {desc.vertex_spv, desc.fragment_spv};
  MOSAIC_TRY(ValidateShaderBlockSizes(assets, paths, desc.block_sizes));
  auto vs = LoadShaderModule(device, assets, desc.vertex_spv, rhi::ShaderStage::Vertex);
  if (!vs) {
    return std::unexpected(vs.error());
  }
  auto fs = LoadShaderModule(device, assets, desc.fragment_spv, rhi::ShaderStage::Fragment);
  if (!fs) {
    DestroyShaders(device, *vs, {}, {});
    return std::unexpected(fs.error());
  }

  ShaderPipeline out;
  out.device_ = &device;
  out.kind_ = Kind::Fullscreen;
  out.fullscreen_desc_ = desc;
  out.vs_ = *vs;
  out.fs_ = *fs;
  MOSAIC_TRY_ASSIGN(out.pipeline_, out.BuildPipeline(device));
  return out;
}

Result<ShaderPipeline> ShaderPipeline::CreateCompute(rhi::RhiDevice &device, const Assets &assets,
                                                     const ComputePipelineDesc &desc) {
  const std::array<std::string_view, 1> paths = {desc.compute_spv};
  MOSAIC_TRY(ValidateShaderBlockSizes(assets, paths, desc.block_sizes));
  auto cs = LoadShaderModule(device, assets, desc.compute_spv, rhi::ShaderStage::Compute);
  if (!cs) {
    return std::unexpected(cs.error());
  }

  ShaderPipeline out;
  out.device_ = &device;
  out.kind_ = Kind::Compute;
  out.compute_desc_ = desc;
  out.cs_ = *cs;
  MOSAIC_TRY_ASSIGN(out.pipeline_, out.BuildPipeline(device));
  return out;
}

VoidResult ShaderPipeline::ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                        rhi::ShaderHandle new_shader) {
  if (!new_shader || kind_ == Kind::None) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "ShaderPipeline::ReloadShader: invalid shader or state"});
  }

  rhi::ShaderHandle *slot = nullptr;
  if (kind_ == Kind::Compute && stage == rhi::ShaderStage::Compute) {
    slot = &cs_;
  } else if ((kind_ == Kind::Material || kind_ == Kind::Fullscreen) &&
             stage == rhi::ShaderStage::Vertex) {
    slot = &vs_;
  } else if ((kind_ == Kind::Material || kind_ == Kind::Fullscreen) &&
             stage == rhi::ShaderStage::Fragment) {
    slot = &fs_;
  } else {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "ShaderPipeline::ReloadShader: stage mismatch"});
  }

  const rhi::ShaderHandle old_shader = *slot;
  *slot = new_shader;
  auto pipe_res = BuildPipeline(device);
  if (!pipe_res) {
    *slot = old_shader;
    return std::unexpected(pipe_res.error());
  }

  if (pipeline_) {
    (void)device.Destroy(pipeline_);
  }
  pipeline_ = *pipe_res;
  if (old_shader) {
    (void)device.Destroy(old_shader);
  }
  return {};
}

void ShaderPipeline::AttachHotReload(ShaderHotReloader &reloader, rhi::RhiDevice &device) {
  subscriptions_.clear();
  self_ = std::make_shared<ShaderPipeline *>(this);
  auto reg = [&](const std::string &path, rhi::ShaderStage stage) {
    if (path.empty()) {
      return;
    }
    const std::string base = path.substr(path.find_last_of("/\\") + 1u);
    subscriptions_.push_back(
        reloader.Subscribe(base, stage, [self = self_, &device](const ShaderReloadEvent &ev) {
          ShaderPipeline *pipe = *self;
          const ShaderBlockSizes &sizes =
              pipe->kind_ == Kind::Material
                  ? pipe->material_desc_.block_sizes
                  : (pipe->kind_ == Kind::Fullscreen ? pipe->fullscreen_desc_.block_sizes
                                                     : pipe->compute_desc_.block_sizes);
          if (auto ok = ValidateReloadSidecar(ev.full_path, sizes); !ok) {
            LOG_ERROR(logcat::LogRender, "Rejecting hot-reloaded shader '{}': {}", ev.filename,
                      ok.error().message);
            return false;
          }
          return static_cast<bool>(pipe->ReloadShader(device, ev.stage, ev.new_shader));
        }));
  };

  if (kind_ == Kind::Material) {
    reg(material_desc_.vertex_spv, rhi::ShaderStage::Vertex);
    reg(material_desc_.fragment_spv, rhi::ShaderStage::Fragment);
  } else if (kind_ == Kind::Fullscreen) {
    reg(fullscreen_desc_.vertex_spv, rhi::ShaderStage::Vertex);
    reg(fullscreen_desc_.fragment_spv, rhi::ShaderStage::Fragment);
  } else if (kind_ == Kind::Compute) {
    reg(compute_desc_.compute_spv, rhi::ShaderStage::Compute);
  }
}

void ShaderPipeline::Destroy(rhi::RhiDevice &device) noexcept {
  subscriptions_.clear();
  DestroyHandle(device, pipeline_);
  DestroyHandle(device, vs_);
  DestroyHandle(device, fs_);
  DestroyHandle(device, cs_);
  kind_ = Kind::None;
  device_ = nullptr;
}

} /* namespace mosaic::gfx */
