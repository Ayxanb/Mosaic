#pragma once

#include <span>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic::rhi {

/// Bindless index 0 is reserved: it means "no resource".
static constexpr i32 BINDLESS_INVALID = 0;

struct BindlessSlot {
  i32 value = BINDLESS_INVALID;

  constexpr BindlessSlot() = default;
  constexpr explicit BindlessSlot(i32 v) : value(v) {}

  static constexpr BindlessSlot Invalid() noexcept { return BindlessSlot{BINDLESS_INVALID}; }
  constexpr bool IsValid() const noexcept { return value > BINDLESS_INVALID; }
  constexpr explicit operator i32() const noexcept { return value; }
  constexpr explicit operator u32() const noexcept { return static_cast<u32>(value); }
  constexpr bool operator==(const BindlessSlot &) const noexcept = default;
};

enum class Format : u32 {
  UNKNOWN,
  R8_UNORM,
  R8_SNORM,
  R8_UINT,
  R8_SINT,
  R8G8_UNORM,
  R8G8_SNORM,
  R8G8_UINT,
  R8G8_SINT,
  R8G8B8A8_UNORM,
  R8G8B8A8_SNORM,
  R8G8B8A8_UINT,
  R8G8B8A8_SINT,
  R8G8B8A8_UNORM_SRGB,
  B8G8R8A8_UNORM,
  B8G8R8A8_UNORM_SRGB,
  R10G10B10A2_UNORM,
  R10G10B10A2_UINT,
  R11G11B10_FLOAT,
  R16_FLOAT,
  R16_UNORM,
  R16_SNORM,
  R16_UINT,
  R16_SINT,
  R16G16_FLOAT,
  R16G16_UNORM,
  R16G16_SNORM,
  R16G16_UINT,
  R16G16_SINT,
  R16G16B16A16_FLOAT,
  R16G16B16A16_UNORM,
  R16G16B16A16_UINT,
  R16G16B16A16_SINT,
  R32_FLOAT,
  R32_UINT,
  R32_SINT,
  R32G32_FLOAT,
  R32G32_UINT,
  R32G32_SINT,
  R32G32B32_FLOAT,
  R32G32B32_UINT,
  R32G32B32_SINT,
  R32G32B32A32_FLOAT,
  R32G32B32A32_UINT,
  R32G32B32A32_SINT,
  D16_UNORM,
  D24_UNORM_S8_UINT,
  D32_FLOAT,
  D32_FLOAT_S8_UINT,
  BC1_UNORM,
  BC1_UNORM_SRGB,
  BC2_UNORM,
  BC2_UNORM_SRGB,
  BC3_UNORM,
  BC3_UNORM_SRGB,
  BC4_UNORM,
  BC4_SNORM,
  BC5_UNORM,
  BC5_SNORM,
  BC6H_UF16,
  BC6H_SF16,
  BC7_UNORM,
  BC7_UNORM_SRGB,
  ETC2_R8G8B8_UNORM,
  ETC2_R8G8B8_UNORM_SRGB,
  ETC2_R8G8B8A1_UNORM,
  ETC2_R8G8B8A1_UNORM_SRGB,
  ETC2_R8G8B8A8_UNORM,
  ETC2_R8G8B8A8_UNORM_SRGB,
  EAC_R11_UNORM,
  EAC_R11_SNORM,
  EAC_RG11_UNORM,
  EAC_RG11_SNORM,
  ASTC_4x4_UNORM,
  ASTC_4x4_UNORM_SRGB,
  ASTC_6x6_UNORM,
  ASTC_6x6_UNORM_SRGB,
  ASTC_8x8_UNORM,
  ASTC_8x8_UNORM_SRGB,
  COUNT
};

enum class PrimitiveTopology : u8 {
  TRIANGLELIST = 0,
  TRIANGLESTRIP,
  POINTLIST,
  LINELIST,
  LINESTRIP,
  PATCHLIST,
  COUNT
};

enum class ComparisonFunc : u8 {
  NEVER = 0,
  LESS,
  EQUAL,
  LESS_EQUAL,
  GREATER,
  NOT_EQUAL,
  GREATER_EQUAL,
  ALWAYS,
  COUNT
};

enum class StencilOp : u8 {
  KEEP = 0,
  ZERO,
  REPLACE,
  INCR_SAT,
  DECR_SAT,
  INVERT,
  INCR,
  DECR,
  COUNT
};

enum class BlendFactor : u8 {
  ZERO = 0,
  ONE,
  SRC_COLOR,
  INV_SRC_COLOR,
  SRC_ALPHA,
  INV_SRC_ALPHA,
  DST_ALPHA,
  INV_DST_ALPHA,
  DST_COLOR,
  INV_DST_COLOR,
  SRC_ALPHA_SAT,
  BLEND_FACTOR,
  INV_BLEND_FACTOR,
  SRC1_COLOR,
  INV_SRC1_COLOR,
  SRC1_ALPHA,
  INV_SRC1_ALPHA,
  COUNT
};

enum class BlendOp : u8 { ADD = 0, SUBTRACT, REV_SUBTRACT, MIN, MAX, COUNT };

enum class FillMode : u8 { WIREFRAME = 0, SOLID, COUNT };
enum class CullMode : u8 { NONE = 0, FRONT, BACK, COUNT };
enum class InputClassification : u8 { PER_VERTEX = 0, PER_INSTANCE, COUNT };
enum class IndexFormat : u8 { UINT16 = 0, UINT32, COUNT };

enum class LoadOp : u8 { LOAD = 0, CLEAR, DONT_CARE, COUNT };
enum class StoreOp : u8 { STORE = 0, DONT_CARE, COUNT };

enum class FilterMode : u8 {
  POINT_MIN_MAG_MIP = 0,
  BILINEAR,
  TRILINEAR,
  ANISOTROPIC,
  COMPARISON_BILINEAR,
  COMPARISON_TRILINEAR,
  COMPARISON_ANISOTROPIC,
  COUNT
};

enum class TextureAddressMode : u8 { WRAP = 0, MIRROR, CLAMP, BORDER, MIRROR_ONCE, COUNT };

enum class LightType : u8 { DIRECTIONAL, POINT, SPOT, COUNT };

/// Sampler parameters. max_anisotropy applies only to the anisotropic filters, where it must be at
/// least 1 and within the device limit. debug_name may be null.
struct SamplerDesc {
  const char *debug_name = nullptr;
  f32 border_color[4] = {0, 0, 0, 0};
  f32 mip_lod_bias = 0.0f;
  f32 min_lod = 0.0f;
  f32 max_lod = 1000.0f;
  u32 max_anisotropy = 16;
  FilterMode filter = FilterMode::BILINEAR;
  TextureAddressMode address_u = TextureAddressMode::WRAP;
  TextureAddressMode address_v = TextureAddressMode::WRAP;
  TextureAddressMode address_w = TextureAddressMode::WRAP;
  ComparisonFunc comparison = ComparisonFunc::NEVER;
};

/// Vertex attributes. An element's shader location is its index in the list.
struct InputLayout {
  struct Element {
    std::string_view semantic_name;
    u32 aligned_offset = U32_MAX; ///< Byte offset; U32_MAX packs after the preceding attributes.
    u32 semantic_index = 0;
    u32 input_slot = 0; ///< Vertex buffer slot.
    u32 instance_step_rate = 0;
    Format format = Format::UNKNOWN;
    InputClassification classification = InputClassification::PER_VERTEX;
  };
  std::vector<Element> elements;
  u32 stride = 0; ///< Bytes per vertex; 0 derives it from the elements.
  /// When not empty it replaces elements and is borrowed: it must outlive pipeline creation.
  std::span<const Element> elements_view{};

  [[nodiscard]] std::span<const Element> Elements() const noexcept {
    return !elements_view.empty() ? elements_view : std::span<const Element>{elements};
  }
  [[nodiscard]] static InputLayout FromSpan(std::span<const Element> view,
                                            u32 vertex_stride = 0) noexcept {
    InputLayout layout{};
    layout.stride = vertex_stride;
    layout.elements_view = view;
    return layout;
  }
};

struct RasterizerState {
  i32 depth_bias = 0;
  f32 depth_bias_clamp = 0.0f;
  f32 slope_scaled_depth_bias = 0.0f;
  FillMode fill_mode = FillMode::SOLID;
  CullMode cull_mode = CullMode::BACK;
  bool depth_clip_enable = true;
  bool multisample_enable = false;
  bool antialiased_line_enable = false;
  bool conservative_raster = false;
};

/// Depth and stencil tests, off by default. The default depth_func suits reverse-Z (cleared to 0).
struct DepthStencilState {
  struct StencilOpDesc {
    StencilOp fail_op = StencilOp::KEEP;
    StencilOp depth_fail_op = StencilOp::KEEP;
    StencilOp pass_op = StencilOp::KEEP;
    ComparisonFunc func = ComparisonFunc::ALWAYS;
  };

  StencilOpDesc front_face;
  StencilOpDesc back_face;

  bool depth_enable = false;
  bool depth_write_mask = true;
  bool stencil_enable = false;
  ComparisonFunc depth_func = ComparisonFunc::GREATER_EQUAL;
  u8 stencil_read_mask = 0xFF;
  u8 stencil_write_mask = 0xFF;
};

/// render_target[0] applies to every color attachment unless independent_blend_enable is set.
struct BlendState {
  struct RenderTargetBlend {
    bool blend_enable = false;
    BlendFactor src_blend = BlendFactor::ONE;
    BlendFactor dst_blend = BlendFactor::ZERO;
    BlendOp blend_op = BlendOp::ADD;
    BlendFactor src_blend_alpha = BlendFactor::ONE;
    BlendFactor dst_blend_alpha = BlendFactor::ZERO;
    BlendOp blend_op_alpha = BlendOp::ADD;
    u8 render_target_write_mask = 0xF;
  };

  RenderTargetBlend render_target[8];

  bool alpha_to_coverage_enable = false;
  bool independent_blend_enable = false;
};

/// In pixels from the top left. A positive h is flipped by the backend so that clip space +Y is up.
struct Viewport {
  f32 x = 0, y = 0, w = 0, h = 0;
  f32 min_depth = 0.0f, max_depth = 1.0f;
};

/// Pixel rectangle from the top left; right and bottom are exclusive edges.
struct Scissor {
  i32 left = 0, top = 0;
  u32 right = 0, bottom = 0;
};

static constexpr u32 kMaxGpuPassTimings = 32u;

/// Duration of one BeginTimestamp / EndTimestamp pair, in milliseconds.
struct GpuPassTiming {
  char name[48]{};
  f64 gpu_ms = 0.0;
  u64 timeline = 0; ///< TimelinePoint::value of the submission it was measured in.
};

} // namespace mosaic::rhi