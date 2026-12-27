#include "vk_rhi.hpp"

#include <array>
#include <type_traits>

namespace mosaic::rhi::detail {
namespace {

template <typename VkT, typename EnumT, size_t N>
constexpr VkT Lookup(const std::array<VkT, N> &table, EnumT value,
                     std::type_identity_t<VkT> fallback) noexcept {
  const auto index = static_cast<size_t>(value);
  return index < N ? table[index] : fallback;
}

constexpr std::array<VkFormat, static_cast<size_t>(Format::COUNT)> kFormatTable = {
    VK_FORMAT_UNDEFINED,                 /* UNKNOWN */
    VK_FORMAT_R8_UNORM,                  /* R8_UNORM */
    VK_FORMAT_R8_SNORM,                  /* R8_SNORM */
    VK_FORMAT_R8_UINT,                   /* R8_UINT */
    VK_FORMAT_R8_SINT,                   /* R8_SINT */
    VK_FORMAT_R8G8_UNORM,                /* R8G8_UNORM */
    VK_FORMAT_R8G8_SNORM,                /* R8G8_SNORM */
    VK_FORMAT_R8G8_UINT,                 /* R8G8_UINT */
    VK_FORMAT_R8G8_SINT,                 /* R8G8_SINT */
    VK_FORMAT_R8G8B8A8_UNORM,            /* R8G8B8A8_UNORM */
    VK_FORMAT_R8G8B8A8_SNORM,            /* R8G8B8A8_SNORM */
    VK_FORMAT_R8G8B8A8_UINT,             /* R8G8B8A8_UINT */
    VK_FORMAT_R8G8B8A8_SINT,             /* R8G8B8A8_SINT */
    VK_FORMAT_R8G8B8A8_SRGB,             /* R8G8B8A8_UNORM_SRGB */
    VK_FORMAT_B8G8R8A8_UNORM,            /* B8G8R8A8_UNORM */
    VK_FORMAT_B8G8R8A8_SRGB,             /* B8G8R8A8_UNORM_SRGB */
    VK_FORMAT_A2B10G10R10_UNORM_PACK32,  /* R10G10B10A2_UNORM */
    VK_FORMAT_A2B10G10R10_UINT_PACK32,   /* R10G10B10A2_UINT */
    VK_FORMAT_B10G11R11_UFLOAT_PACK32,   /* R11G11B10_FLOAT */
    VK_FORMAT_R16_SFLOAT,                /* R16_FLOAT */
    VK_FORMAT_R16_UNORM,                 /* R16_UNORM */
    VK_FORMAT_R16_SNORM,                 /* R16_SNORM */
    VK_FORMAT_R16_UINT,                  /* R16_UINT */
    VK_FORMAT_R16_SINT,                  /* R16_SINT */
    VK_FORMAT_R16G16_SFLOAT,             /* R16G16_FLOAT */
    VK_FORMAT_R16G16_UNORM,              /* R16G16_UNORM */
    VK_FORMAT_R16G16_SNORM,              /* R16G16_SNORM */
    VK_FORMAT_R16G16_UINT,               /* R16G16_UINT */
    VK_FORMAT_R16G16_SINT,               /* R16G16_SINT */
    VK_FORMAT_R16G16B16A16_SFLOAT,       /* R16G16B16A16_FLOAT */
    VK_FORMAT_R16G16B16A16_UNORM,        /* R16G16B16A16_UNORM */
    VK_FORMAT_R16G16B16A16_UINT,         /* R16G16B16A16_UINT */
    VK_FORMAT_R16G16B16A16_SINT,         /* R16G16B16A16_SINT */
    VK_FORMAT_R32_SFLOAT,                /* R32_FLOAT */
    VK_FORMAT_R32_UINT,                  /* R32_UINT */
    VK_FORMAT_R32_SINT,                  /* R32_SINT */
    VK_FORMAT_R32G32_SFLOAT,             /* R32G32_FLOAT */
    VK_FORMAT_R32G32_UINT,               /* R32G32_UINT */
    VK_FORMAT_R32G32_SINT,               /* R32G32_SINT */
    VK_FORMAT_R32G32B32_SFLOAT,          /* R32G32B32_FLOAT */
    VK_FORMAT_R32G32B32_UINT,            /* R32G32B32_UINT */
    VK_FORMAT_R32G32B32_SINT,            /* R32G32B32_SINT */
    VK_FORMAT_R32G32B32A32_SFLOAT,       /* R32G32B32A32_FLOAT */
    VK_FORMAT_R32G32B32A32_UINT,         /* R32G32B32A32_UINT */
    VK_FORMAT_R32G32B32A32_SINT,         /* R32G32B32A32_SINT */
    VK_FORMAT_D16_UNORM,                 /* D16_UNORM */
    VK_FORMAT_D24_UNORM_S8_UINT,         /* D24_UNORM_S8_UINT */
    VK_FORMAT_D32_SFLOAT,                /* D32_FLOAT */
    VK_FORMAT_D32_SFLOAT_S8_UINT,        /* D32_FLOAT_S8_UINT */
    VK_FORMAT_BC1_RGBA_UNORM_BLOCK,      /* BC1_UNORM */
    VK_FORMAT_BC1_RGBA_SRGB_BLOCK,       /* BC1_UNORM_SRGB */
    VK_FORMAT_BC2_UNORM_BLOCK,           /* BC2_UNORM */
    VK_FORMAT_BC2_SRGB_BLOCK,            /* BC2_UNORM_SRGB */
    VK_FORMAT_BC3_UNORM_BLOCK,           /* BC3_UNORM */
    VK_FORMAT_BC3_SRGB_BLOCK,            /* BC3_UNORM_SRGB */
    VK_FORMAT_BC4_UNORM_BLOCK,           /* BC4_UNORM */
    VK_FORMAT_BC4_SNORM_BLOCK,           /* BC4_SNORM */
    VK_FORMAT_BC5_UNORM_BLOCK,           /* BC5_UNORM */
    VK_FORMAT_BC5_SNORM_BLOCK,           /* BC5_SNORM */
    VK_FORMAT_BC6H_UFLOAT_BLOCK,         /* BC6H_UF16 */
    VK_FORMAT_BC6H_SFLOAT_BLOCK,         /* BC6H_SF16 */
    VK_FORMAT_BC7_UNORM_BLOCK,           /* BC7_UNORM */
    VK_FORMAT_BC7_SRGB_BLOCK,            /* BC7_UNORM_SRGB */
    VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,   /* ETC2_R8G8B8_UNORM */
    VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,    /* ETC2_R8G8B8_UNORM_SRGB */
    VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK, /* ETC2_R8G8B8A1_UNORM */
    VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK,  /* ETC2_R8G8B8A1_UNORM_SRGB */
    VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, /* ETC2_R8G8B8A8_UNORM */
    VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,  /* ETC2_R8G8B8A8_UNORM_SRGB */
    VK_FORMAT_EAC_R11_UNORM_BLOCK,       /* EAC_R11_UNORM */
    VK_FORMAT_EAC_R11_SNORM_BLOCK,       /* EAC_R11_SNORM */
    VK_FORMAT_EAC_R11G11_UNORM_BLOCK,    /* EAC_RG11_UNORM */
    VK_FORMAT_EAC_R11G11_SNORM_BLOCK,    /* EAC_RG11_SNORM */
    VK_FORMAT_ASTC_4x4_UNORM_BLOCK,      /* ASTC_4x4_UNORM */
    VK_FORMAT_ASTC_4x4_SRGB_BLOCK,       /* ASTC_4x4_UNORM_SRGB */
    VK_FORMAT_ASTC_6x6_UNORM_BLOCK,      /* ASTC_6x6_UNORM */
    VK_FORMAT_ASTC_6x6_SRGB_BLOCK,       /* ASTC_6x6_UNORM_SRGB */
    VK_FORMAT_ASTC_8x8_UNORM_BLOCK,      /* ASTC_8x8_UNORM */
    VK_FORMAT_ASTC_8x8_SRGB_BLOCK,       /* ASTC_8x8_UNORM_SRGB */
};
static_assert(kFormatTable.size() == static_cast<size_t>(Format::COUNT));

constexpr std::array<VkCompareOp, static_cast<size_t>(ComparisonFunc::COUNT)> kCompareOpTable = {
    VK_COMPARE_OP_NEVER,            /* NEVER */
    VK_COMPARE_OP_LESS,             /* LESS */
    VK_COMPARE_OP_EQUAL,            /* EQUAL */
    VK_COMPARE_OP_LESS_OR_EQUAL,    /* LESS_EQUAL */
    VK_COMPARE_OP_GREATER,          /* GREATER */
    VK_COMPARE_OP_NOT_EQUAL,        /* NOT_EQUAL */
    VK_COMPARE_OP_GREATER_OR_EQUAL, /* GREATER_EQUAL */
    VK_COMPARE_OP_ALWAYS,           /* ALWAYS */
};
static_assert(kCompareOpTable.size() == static_cast<size_t>(ComparisonFunc::COUNT));

constexpr std::array<VkBlendFactor, static_cast<size_t>(BlendFactor::COUNT)> kBlendFactorTable = {
    VK_BLEND_FACTOR_ZERO,                     /* ZERO */
    VK_BLEND_FACTOR_ONE,                      /* ONE */
    VK_BLEND_FACTOR_SRC_COLOR,                /* SRC_COLOR */
    VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,      /* INV_SRC_COLOR */
    VK_BLEND_FACTOR_SRC_ALPHA,                /* SRC_ALPHA */
    VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,      /* INV_SRC_ALPHA */
    VK_BLEND_FACTOR_DST_ALPHA,                /* DST_ALPHA */
    VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,      /* INV_DST_ALPHA */
    VK_BLEND_FACTOR_DST_COLOR,                /* DST_COLOR */
    VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,      /* INV_DST_COLOR */
    VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,       /* SRC_ALPHA_SAT */
    VK_BLEND_FACTOR_CONSTANT_COLOR,           /* BLEND_FACTOR */
    VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, /* INV_BLEND_FACTOR */
    VK_BLEND_FACTOR_SRC1_COLOR,               /* SRC1_COLOR */
    VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,     /* INV_SRC1_COLOR */
    VK_BLEND_FACTOR_SRC1_ALPHA,               /* SRC1_ALPHA */
    VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,     /* INV_SRC1_ALPHA */
};
static_assert(kBlendFactorTable.size() == static_cast<size_t>(BlendFactor::COUNT));

constexpr std::array<VkBlendOp, static_cast<size_t>(BlendOp::COUNT)> kBlendOpTable = {
    VK_BLEND_OP_ADD,              /* ADD */
    VK_BLEND_OP_SUBTRACT,         /* SUBTRACT */
    VK_BLEND_OP_REVERSE_SUBTRACT, /* REV_SUBTRACT */
    VK_BLEND_OP_MIN,              /* MIN */
    VK_BLEND_OP_MAX,              /* MAX */
};
static_assert(kBlendOpTable.size() == static_cast<size_t>(BlendOp::COUNT));

constexpr std::array<VkPrimitiveTopology, static_cast<size_t>(PrimitiveTopology::COUNT)>
    kTopologyTable = {
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,  /* TRIANGLELIST */
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, /* TRIANGLESTRIP */
        VK_PRIMITIVE_TOPOLOGY_POINT_LIST,     /* POINTLIST */
        VK_PRIMITIVE_TOPOLOGY_LINE_LIST,      /* LINELIST */
        VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,     /* LINESTRIP */
        VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,     /* PATCHLIST */
};
static_assert(kTopologyTable.size() == static_cast<size_t>(PrimitiveTopology::COUNT));

constexpr std::array<VkCullModeFlags, static_cast<size_t>(CullMode::COUNT)> kCullModeTable = {
    VK_CULL_MODE_NONE,      /* NONE */
    VK_CULL_MODE_FRONT_BIT, /* FRONT */
    VK_CULL_MODE_BACK_BIT,  /* BACK */
};
static_assert(kCullModeTable.size() == static_cast<size_t>(CullMode::COUNT));

constexpr std::array<VkPolygonMode, static_cast<size_t>(FillMode::COUNT)> kFillModeTable = {
    VK_POLYGON_MODE_LINE, /* WIREFRAME */
    VK_POLYGON_MODE_FILL, /* SOLID */
};
static_assert(kFillModeTable.size() == static_cast<size_t>(FillMode::COUNT));

constexpr std::array<VkStencilOp, static_cast<size_t>(StencilOp::COUNT)> kStencilOpTable = {
    VK_STENCIL_OP_KEEP,                /* KEEP */
    VK_STENCIL_OP_ZERO,                /* ZERO */
    VK_STENCIL_OP_REPLACE,             /* REPLACE */
    VK_STENCIL_OP_INCREMENT_AND_CLAMP, /* INCR_SAT */
    VK_STENCIL_OP_DECREMENT_AND_CLAMP, /* DECR_SAT */
    VK_STENCIL_OP_INVERT,              /* INVERT */
    VK_STENCIL_OP_INCREMENT_AND_WRAP,  /* INCR */
    VK_STENCIL_OP_DECREMENT_AND_WRAP,  /* DECR */
};
static_assert(kStencilOpTable.size() == static_cast<size_t>(StencilOp::COUNT));

constexpr std::array<VkFilter, static_cast<size_t>(FilterMode::COUNT)> kFilterTable = {
    VK_FILTER_NEAREST, /* POINT_MIN_MAG_MIP */
    VK_FILTER_LINEAR,  /* BILINEAR */
    VK_FILTER_LINEAR,  /* TRILINEAR */
    VK_FILTER_LINEAR,  /* ANISOTROPIC */
    VK_FILTER_LINEAR,  /* COMPARISON_BILINEAR */
    VK_FILTER_LINEAR,  /* COMPARISON_TRILINEAR */
    VK_FILTER_LINEAR,  /* COMPARISON_ANISOTROPIC */
};
static_assert(kFilterTable.size() == static_cast<size_t>(FilterMode::COUNT));

constexpr std::array<VkSamplerMipmapMode, static_cast<size_t>(FilterMode::COUNT)> kMipmapModeTable =
    {
        VK_SAMPLER_MIPMAP_MODE_NEAREST, /* POINT_MIN_MAG_MIP */
        VK_SAMPLER_MIPMAP_MODE_NEAREST, /* BILINEAR */
        VK_SAMPLER_MIPMAP_MODE_LINEAR,  /* TRILINEAR */
        VK_SAMPLER_MIPMAP_MODE_LINEAR,  /* ANISOTROPIC */
        VK_SAMPLER_MIPMAP_MODE_NEAREST, /* COMPARISON_BILINEAR */
        VK_SAMPLER_MIPMAP_MODE_LINEAR,  /* COMPARISON_TRILINEAR */
        VK_SAMPLER_MIPMAP_MODE_LINEAR,  /* COMPARISON_ANISOTROPIC */
};
static_assert(kMipmapModeTable.size() == static_cast<size_t>(FilterMode::COUNT));

constexpr std::array<VkSamplerAddressMode, static_cast<size_t>(TextureAddressMode::COUNT)>
    kAddressModeTable = {
        VK_SAMPLER_ADDRESS_MODE_REPEAT,               /* WRAP */
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,      /* MIRROR */
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,        /* CLAMP */
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,      /* BORDER */
        VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE, /* MIRROR_ONCE */
};
static_assert(kAddressModeTable.size() == static_cast<size_t>(TextureAddressMode::COUNT));

} /* namespace */

VkFormat ToVkFormat(Format fmt) { return Lookup(kFormatTable, fmt, VK_FORMAT_UNDEFINED); }

VkCompareOp ToVkCompareOp(ComparisonFunc func) {
  return Lookup(kCompareOpTable, func, VK_COMPARE_OP_ALWAYS);
}

VkBlendFactor ToVkBlendFactor(BlendFactor factor) {
  return Lookup(kBlendFactorTable, factor, VK_BLEND_FACTOR_ONE);
}

VkBlendOp ToVkBlendOp(BlendOp op) { return Lookup(kBlendOpTable, op, VK_BLEND_OP_ADD); }

VkPrimitiveTopology ToVkTopology(PrimitiveTopology topo) {
  return Lookup(kTopologyTable, topo, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
}

VkCullModeFlags ToVkCullMode(CullMode cull) {
  return Lookup(kCullModeTable, cull, VK_CULL_MODE_BACK_BIT);
}

VkPolygonMode ToVkFillMode(FillMode fill) {
  return Lookup(kFillModeTable, fill, VK_POLYGON_MODE_FILL);
}

VkStencilOp ToVkStencilOp(StencilOp op) { return Lookup(kStencilOpTable, op, VK_STENCIL_OP_KEEP); }

VkFilter ToVkFilter(FilterMode filter) { return Lookup(kFilterTable, filter, VK_FILTER_LINEAR); }

VkSamplerMipmapMode ToVkMipmapMode(FilterMode filter) {
  return Lookup(kMipmapModeTable, filter, VK_SAMPLER_MIPMAP_MODE_LINEAR);
}

VkSamplerAddressMode ToVkAddressMode(TextureAddressMode mode) {
  return Lookup(kAddressModeTable, mode, VK_SAMPLER_ADDRESS_MODE_REPEAT);
}

} /* namespace mosaic::rhi::detail */