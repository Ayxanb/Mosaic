#pragma once

#include <span>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::assets {
struct DecodedTexture;
} // namespace mosaic::assets

namespace mosaic::gfx {

/// GPU-resident 2D texture and its bindless SampledImage descriptor index.
struct GpuTexture2D {
  rhi::TextureHandle texture{};
  u32 bindless_slot = 0u;
  u32 width = 0u;
  u32 height = 0u;
  u32 mip_levels = 1u;
  bool srgb = true; ///< UpdateTexture2D filters the mips it generates in this color space.
};

/// GPU-resident cubemap texture and its bindless SampledImage descriptor index.
struct GpuCubemap {
  rhi::TextureHandle texture{};
  u32 bindless_slot = 0u;
  u32 size = 0u;
  u32 mip_levels = 1u;
};

/// GPU resources for split-sum image-based lighting (prefiltered environment cubemap, GGX BRDF
/// integration LUT, and linear clamp sampler).
struct ProceduralIblResources {
  GpuCubemap env_cubemap{};
  GpuTexture2D brdf_lut{};
  rhi::SamplerHandle sampler{};
  u32 sampler_bindless = 0u;
};

/// Parameters controlling CPU generation of the procedural sky IBL cubemap and GGX split-sum BRDF
/// lookup table. Colors are linear HDR, sun_dir points toward the sun in +Y-up world space, and the
/// sizes are face and LUT edges in texels (raised to at least 4 and 16).
struct ProceduralSkyIblDesc {
  glm::vec3 sun_dir{0.45f, 0.72f, 0.52f};
  glm::vec3 sun_color{1.0f, 0.95f, 0.88f};
  glm::vec3 sky_zenith{0.18f, 0.42f, 0.85f};
  glm::vec3 sky_horizon{0.76f, 0.82f, 0.90f};
  glm::vec3 ground_color{0.22f, 0.20f, 0.17f};
  u32 cubemap_size = 64u;
  u32 brdf_lut_size = 128u;
};

/// Uploads tightly-packed RGBA8 texels (4-byte formats only) to a new GPU 2D texture, optionally
/// generating a full 2x2 box-filtered mip chain on CPU and staging all levels through uploader.
/// Records a transition to ShaderReadOnly into enc and registers the SampledImage bindless slot.
/// Like every upload here, it only records into enc: submit that encoder (StagingUploader::Submit
/// or Track) before sampling. The caller owns the result.
[[nodiscard]] MOSAIC_GFX_API Result<GpuTexture2D>
UploadTexture2D(rhi::RhiDevice &device, StagingUploader &uploader, rhi::CommandEncoder &enc,
                u32 width, u32 height, std::span<const u8> rgba8,
                rhi::Format format = rhi::Format::R8G8B8A8_UNORM_SRGB, bool generate_mips = true);

/// Uploads a pre-compressed block-compressed 2D texture (BC1/BC3/BC4/BC5/BC7) with one span per mip
/// level, largest first, and records a transition to ShaderReadOnly.
[[nodiscard]] MOSAIC_GFX_API Result<GpuTexture2D>
UploadTexture2DCompressed(rhi::RhiDevice &device, StagingUploader &uploader,
                          rhi::CommandEncoder &enc, u32 width, u32 height, rhi::Format format,
                          std::span<const std::span<const u8>> mip_data);

/// Records the upload of an already decoded 2D texture, for example one decoded on a worker thread.
/// An uncompressed texture holding only a base level gets generated mips. Arrays and cubemaps are
/// rejected.
[[nodiscard]] MOSAIC_GFX_API Result<GpuTexture2D>
UploadDecodedTexture2D(rhi::RhiDevice &device, StagingUploader &uploader, rhi::CommandEncoder &enc,
                       const assets::DecodedTexture &texture);

/// Reads path through assets, decodes it (KTX2, DDS, or an image such as PNG/JPEG) and records the
/// upload of a sampled 2D texture. Block-compressed and multi-level files keep their mip chain; an
/// uncompressed source holding only a base level (any image) gets generated mips. srgb selects the
/// color space of sources that do not state one (images and legacy DDS). Arrays, cubemaps and 3D
/// textures are rejected.
[[nodiscard]] MOSAIC_GFX_API Result<GpuTexture2D>
LoadTexture2D(rhi::RhiDevice &device, StagingUploader &uploader, rhi::CommandEncoder &enc,
              const Assets &assets, std::string_view path, bool srgb = true);

/// Updates an existing GPU 2D texture in place with tightly-packed RGBA8 texels, for runtime
/// procedural textures such as minimaps, biome maps or dynamic font atlases. The texture must be in
/// ShaderReadOnly and is returned to it. With generate_mips false only mip 0 is written.
[[nodiscard]] MOSAIC_GFX_API VoidResult
UpdateTexture2D(rhi::RhiDevice &device, StagingUploader &uploader, rhi::CommandEncoder &enc,
                const GpuTexture2D &target, std::span<const u8> rgba8, bool generate_mips = false);

/// Uploads an RGBA16F cubemap with all 6 faces (+X, -X, +Y, -Y, +Z, -Z) and mip_levels levels
/// through uploader. face_mip_rgba16f holds 6 * mip_levels spans, indexed face * mip_levels + mip,
/// of half-float RGBA. Records a transition to ShaderReadOnly and registers the SampledImage
/// bindless slot.
[[nodiscard]] MOSAIC_GFX_API Result<GpuCubemap>
UploadCubemapRgba16F(rhi::RhiDevice &device, StagingUploader &uploader, rhi::CommandEncoder &enc,
                     u32 size, u32 mip_levels,
                     std::span<const std::span<const u16>> face_mip_rgba16f);

/// Generates a procedural prefiltered HDR sky cubemap (up to 6 mips: GGX roughness chain with
/// hemisphere diffuse irradiance in the coarsest), a 2D GGX split-sum BRDF integration LUT and a
/// linear clamp sampler, uploading through uploader. The CPU work is done in the call.
[[nodiscard]] MOSAIC_GFX_API Result<ProceduralIblResources>
GenerateProceduralSkyIbl(rhi::RhiDevice &device, StagingUploader &uploader,
                         rhi::CommandEncoder &enc, const ProceduralSkyIblDesc &desc = {});

/// The Destroy functions release the handles and reset the struct; the device defers the release
/// while the GPU uses them.
MOSAIC_GFX_API void DestroyTexture2D(rhi::RhiDevice &device, GpuTexture2D &tex) noexcept;

MOSAIC_GFX_API void DestroyCubemap(rhi::RhiDevice &device, GpuCubemap &cube) noexcept;

MOSAIC_GFX_API void DestroyProceduralIbl(rhi::RhiDevice &device,
                                         ProceduralIblResources &ibl) noexcept;

/// Creates a linear repeating sampler for tiled PBR textures. max_anisotropy is clamped to [1, 16];
/// 1 gives plain trilinear. The caller destroys the sampler.
[[nodiscard]] MOSAIC_GFX_API Result<rhi::SamplerHandle>
CreateLinearRepeatSampler(rhi::RhiDevice &device, f32 max_anisotropy = 8.0f);

/// Creates a linear clamped sampler suitable for non-repeating textures and lookup tables.
[[nodiscard]] MOSAIC_GFX_API Result<rhi::SamplerHandle>
CreateLinearClampSampler(rhi::RhiDevice &device);

} // namespace mosaic::gfx
