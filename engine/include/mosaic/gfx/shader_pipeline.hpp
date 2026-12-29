#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx {

/// Surface alpha handling and blending mode for PBR and custom materials. AlphaClip uses the same
/// pipeline state as Opaque: the shader discards.
enum class MaterialBlendMode : u8 {
  Opaque = 0u,
  AlphaClip = 1u,
  AlphaBlend = 2u,
  Additive = 3u,
};

/// Blending mode for vertex-less fullscreen shader passes.
enum class FullscreenBlendMode : u8 {
  Replace = 0u,
  AlphaBlend = 1u,
  Additive = 2u,
};

/// The C++ size of one uniform block, matched by the shader's struct name.
struct UniformBlockSize {
  std::string type_name{};
  u32 bytes = 0u;
};

/// sizeof the C++ structs a pipeline feeds to its shaders, checked against the .json sidecars
/// when the pipeline is created. Empty (the default) checks nothing and reads no sidecar.
struct ShaderBlockSizes {
  u32 push_constants = 0u; ///< 0 leaves push constants unchecked.
  std::vector<UniformBlockSize> uniform_blocks{};
};

/// Compares expected with the reflected blocks of the named shaders (one pipeline's stages) for a
/// device with caps. A C++ struct matches when it covers the shader block and exceeds it by no more
/// than padding to 16 bytes. Fails on a mismatch, on a declared block that no stage has, and on a
/// missing or unreadable sidecar.
[[nodiscard]] MOSAIC_GFX_API VoidResult ValidateShaderBlockSizes(
    const rhi::DeviceCaps &caps, const Assets &assets, std::span<const std::string_view> shaders,
    const ShaderBlockSizes &expected);

/// Descriptor for a custom 3D material graphics pipeline using Mosaic's standard MeshVertex layout
/// and Reverse-Z depth defaults. blend_mode applies to every color target; depth_format UNKNOWN
/// disables depth. Shaders are named as for LoadShaderModule.
struct MaterialPipelineDesc {
  std::string vertex_shader{};
  std::string fragment_shader{};
  std::string vertex_entry = "vertexMain";
  std::string fragment_entry = "fragmentMain";
  std::vector<rhi::Format> color_formats{rhi::Format::R16G16B16A16_FLOAT};
  rhi::Format depth_format = rhi::Format::D32_FLOAT;
  u32 samples = 1u;
  MaterialBlendMode blend_mode = MaterialBlendMode::Opaque;
  rhi::CullMode cull_mode = rhi::CullMode::BACK;
  rhi::FrontFace front_face = rhi::FrontFace::CounterClockwise;
  bool depth_test = true;
  bool depth_write = true;
  rhi::ComparisonFunc depth_func = rhi::ComparisonFunc::GREATER_EQUAL;
  std::string debug_name = "CustomMaterial";
  ShaderBlockSizes block_sizes{};
};

/// Descriptor for a vertex-less fullscreen triangle pass (post-process, sky, custom screen-space
/// effects).
struct FullscreenPipelineDesc {
  std::string vertex_shader{};
  std::string fragment_shader{};
  std::string vertex_entry = "vertexMain";
  std::string fragment_entry = "fragmentMain";
  rhi::Format color_format = rhi::Format::R16G16B16A16_FLOAT;
  u32 samples = 1u;
  FullscreenBlendMode blend_mode = FullscreenBlendMode::Replace;
  std::string debug_name = "CustomFullscreen";
  ShaderBlockSizes block_sizes{};
};

/// Descriptor for a compute shader pipeline.
struct ComputePipelineDesc {
  std::string compute_shader{};
  std::string entry = "computeMain";
  std::string debug_name = "CustomCompute";
  ShaderBlockSizes block_sizes{};
};

/// Move-only GPU shader + pipeline wrapper with factory builders for custom materials, fullscreen
/// passes and compute shaders, plus ShaderHotReloader integration. The destructor and move
/// assignment release what the object holds, so it must not outlive its device.
class MOSAIC_GFX_API ShaderPipeline {
public:
  ShaderPipeline() = default;
  ShaderPipeline(const ShaderPipeline &) = delete;
  ShaderPipeline &operator=(const ShaderPipeline &) = delete;
  ShaderPipeline(ShaderPipeline &&other) noexcept;
  ShaderPipeline &operator=(ShaderPipeline &&other) noexcept;
  ~ShaderPipeline();

  [[nodiscard]] static Result<ShaderPipeline>
  CreateMaterial(rhi::RhiDevice &device, const Assets &assets, const MaterialPipelineDesc &desc);

  [[nodiscard]] static Result<ShaderPipeline> CreateFullscreen(rhi::RhiDevice &device,
                                                               const Assets &assets,
                                                               const FullscreenPipelineDesc &desc);

  [[nodiscard]] static Result<ShaderPipeline>
  CreateCompute(rhi::RhiDevice &device, const Assets &assets, const ComputePipelineDesc &desc);

  /// Rebuilds this pipeline when one of its shaders reloads, matched by file name, until it is
  /// destroyed. The subscription follows the object when it moves; device must outlive it.
  void AttachHotReload(ShaderHotReloader &reloader, rhi::RhiDevice &device);
  /// Rebuilds with new_shader for that stage. On success the pipeline owns it and Handle() changes;
  /// on failure the old pipeline stays and the caller keeps new_shader. Block sizes are not checked
  /// again.
  [[nodiscard]] VoidResult ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                        rhi::ShaderHandle new_shader);
  /// Releases early. Also ends the hot reload subscriptions.
  void Destroy(rhi::RhiDevice &device) noexcept;

  [[nodiscard]] rhi::PipelineHandle Handle() const noexcept { return pipeline_; }
  [[nodiscard]] bool IsValid() const noexcept { return static_cast<bool>(pipeline_); }
  [[nodiscard]] explicit operator bool() const noexcept { return IsValid(); }
  [[nodiscard]] bool IsCompute() const noexcept { return kind_ == Kind::Compute; }

private:
  enum class Kind : u8 { None = 0u, Material = 1u, Fullscreen = 2u, Compute = 3u };

  [[nodiscard]] Result<rhi::PipelineHandle> BuildPipeline(rhi::RhiDevice &device) const;

  rhi::RhiDevice *device_ = nullptr;
  Kind kind_ = Kind::None;
  MaterialPipelineDesc material_desc_{};
  FullscreenPipelineDesc fullscreen_desc_{};
  ComputePipelineDesc compute_desc_{};
  rhi::ShaderHandle vs_{};
  rhi::ShaderHandle fs_{};
  rhi::ShaderHandle cs_{};
  rhi::PipelineHandle pipeline_{};
  std::shared_ptr<ShaderPipeline *> self_{}; // what the hot reload callbacks act on
  std::vector<ShaderSubscription> subscriptions_{};
};

} // namespace mosaic::gfx
