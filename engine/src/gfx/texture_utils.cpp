#include <mosaic/gfx/texture_utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/texture_loader.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

namespace mosaic::gfx {

namespace {

constexpr f32 kPi = 3.14159265359f;

[[nodiscard]] rhi::PipelineStage SampledShaderStages(const rhi::RhiDevice &device) noexcept {
  rhi::PipelineStage stages = rhi::PipelineStage::VertexShader | rhi::PipelineStage::FragmentShader;
  if (device.GetCaps().tessellation_shader) {
    stages |= rhi::PipelineStage::TessellationEvaluation;
  }
  return stages;
}

[[nodiscard]] bool IsSrgbTextureFormat(rhi::Format format) noexcept {
  return format == rhi::Format::R8G8B8A8_UNORM_SRGB || format == rhi::Format::B8G8R8A8_UNORM_SRGB;
}

/* Converts an IEEE 754 binary32 float to binary16 half-float with
 * round-to-nearest-even and safe saturation for large HDR values. */
[[nodiscard]] u16 FloatToHalf(f32 value) noexcept {
  const u32 bits = std::bit_cast<u32>(value);
  const u32 sign = (bits >> 16u) & 0x8000u;
  const u32 abs_bits = bits & 0x7FFFFFFFu;

  if (abs_bits >= 0x47800000u) {
    /* NaN or overflow: preserve NaN, otherwise clamp to max finite half. */
    if (abs_bits > 0x7F800000u) {
      return static_cast<u16>(sign | 0x7E00u);
    }
    return static_cast<u16>(sign | 0x7BFFu);
  }

  if (abs_bits < 0x38800000u) {
    /* Subnormal or underflow to zero. */
    if (abs_bits < 0x33000000u) {
      return static_cast<u16>(sign);
    }
    const u32 exp = abs_bits >> 23u;
    const u32 mant = (abs_bits & 0x007FFFFFu) | 0x00800000u;
    const u32 shift = 126u - exp;
    const u32 half_mant = (mant + ((1u << (shift - 1u)) - 1u) + ((mant >> shift) & 1u)) >> shift;
    return static_cast<u16>(sign | half_mant);
  }

  const u32 exp = ((abs_bits >> 23u) - 112u) << 10u;
  const u32 mant = abs_bits & 0x007FFFFFu;
  const u32 rounded = (mant + 0x00000FFFu + ((mant >> 13u) & 1u)) >> 13u;
  return static_cast<u16>(sign | (exp + rounded));
}

[[nodiscard]] f32 Smoothstep(f32 edge0, f32 edge1, f32 x) noexcept {
  const f32 denom = edge1 - edge0;
  if (std::abs(denom) <= 1e-8f) {
    return (x >= edge1) ? 1.0f : 0.0f;
  }
  const f32 t = std::clamp((x - edge0) / denom, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] glm::vec3 SafeNormalize(const glm::vec3 &v, const glm::vec3 &fallback) noexcept {
  const f32 len_sq = glm::dot(v, v);
  if (len_sq <= 1e-12f) {
    return fallback;
  }
  return v / std::sqrt(len_sq);
}

/* Maps cubemap face index [0..5] (+X, -X, +Y, -Y, +Z, -Z) and normalized
 * face coordinates u, v in [-1, 1] to a unit 3D direction vector. */
[[nodiscard]] glm::vec3 CubemapFaceDirection(u32 face, f32 u, f32 v) noexcept {
  glm::vec3 d{0.0f, 1.0f, 0.0f};
  switch (face) {
  case 0u:
    d = glm::vec3{1.0f, -v, -u};
    break;
  case 1u:
    d = glm::vec3{-1.0f, -v, u};
    break;
  case 2u:
    d = glm::vec3{u, 1.0f, v};
    break;
  case 3u:
    d = glm::vec3{u, -1.0f, -v};
    break;
  case 4u:
    d = glm::vec3{u, -v, 1.0f};
    break;
  default:
    d = glm::vec3{-u, -v, -1.0f};
    break;
  }
  return SafeNormalize(d, glm::vec3{0.0f, 1.0f, 0.0f});
}

[[nodiscard]] f32 RadicalInverseVdC(u32 bits) noexcept {
  bits = (bits << 16u) | (bits >> 16u);
  bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
  bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
  bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
  bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
  return static_cast<f32>(bits) * 2.3283064365386963e-10f;
}

[[nodiscard]] glm::vec2 Hammersley(u32 i, u32 n) noexcept {
  return glm::vec2{static_cast<f32>(i) / static_cast<f32>(n), RadicalInverseVdC(i)};
}

void BuildTangentBasis(const glm::vec3 &n, glm::vec3 &out_t, glm::vec3 &out_b) noexcept {
  const glm::vec3 up =
      (std::abs(n.y) < 0.999f) ? glm::vec3{0.0f, 1.0f, 0.0f} : glm::vec3{1.0f, 0.0f, 0.0f};
  out_t = SafeNormalize(glm::cross(up, n), glm::vec3{1.0f, 0.0f, 0.0f});
  out_b = glm::cross(n, out_t);
}

[[nodiscard]] glm::vec3 ImportanceSampleGGX(const glm::vec2 &xi, const glm::vec3 &n,
                                            const glm::vec3 &t, const glm::vec3 &b,
                                            f32 roughness) noexcept {
  const f32 a = roughness * roughness;
  const f32 phi = 2.0f * kPi * xi.x;
  const f32 cos_theta = std::sqrt(std::max((1.0f - xi.y) / (1.0f + (a * a - 1.0f) * xi.y), 0.0f));
  const f32 sin_theta = std::sqrt(std::max(1.0f - cos_theta * cos_theta, 0.0f));

  const glm::vec3 h_local{std::cos(phi) * sin_theta, std::sin(phi) * sin_theta, cos_theta};
  return SafeNormalize(t * h_local.x + b * h_local.y + n * h_local.z, n);
}

[[nodiscard]] f32 GeometrySchlickGGXIbl(f32 ndotx, f32 roughness) noexcept {
  const f32 k = (roughness * roughness) * 0.5f;
  return ndotx / std::max(ndotx * (1.0f - k) + k, 1e-6f);
}

[[nodiscard]] f32 GeometrySmithIbl(f32 ndotv, f32 ndotl, f32 roughness) noexcept {
  return GeometrySchlickGGXIbl(ndotv, roughness) * GeometrySchlickGGXIbl(ndotl, roughness);
}

/* Evaluates the Karis split-sum GGX BRDF integration LUT texel (scale, bias)
 * using Hammersley importance sampling. */
[[nodiscard]] glm::vec2 IntegrateBrdfTexel(f32 ndotv, f32 roughness) noexcept {
  const f32 clamped_ndotv = std::clamp(ndotv, 1e-4f, 1.0f);
  const f32 clamped_rough = std::clamp(roughness, 0.02f, 1.0f);

  const glm::vec3 v{std::sqrt(std::max(1.0f - clamped_ndotv * clamped_ndotv, 0.0f)), 0.0f,
                    clamped_ndotv};
  const glm::vec3 n{0.0f, 0.0f, 1.0f};
  const glm::vec3 t{1.0f, 0.0f, 0.0f};
  const glm::vec3 b{0.0f, 1.0f, 0.0f};

  constexpr u32 kSampleCount = 64u;
  f32 scale_accum = 0.0f;
  f32 bias_accum = 0.0f;

  for (u32 i = 0u; i < kSampleCount; ++i) {
    const glm::vec2 xi = Hammersley(i, kSampleCount);
    const glm::vec3 h = ImportanceSampleGGX(xi, n, t, b, clamped_rough);
    const glm::vec3 l = SafeNormalize(2.0f * glm::dot(v, h) * h - v, glm::vec3{0.0f, 0.0f, 1.0f});

    const f32 ndotl = std::max(l.z, 0.0f);
    const f32 ndoth = std::max(h.z, 0.0f);
    const f32 vdoth = std::max(glm::dot(v, h), 0.0f);

    if (ndotl > 0.0f) {
      const f32 g = GeometrySmithIbl(clamped_ndotv, ndotl, clamped_rough);
      const f32 g_vis = (g * vdoth) / std::max(ndoth * clamped_ndotv, 1e-5f);
      const f32 one_minus = std::clamp(1.0f - vdoth, 0.0f, 1.0f);
      const f32 fc = one_minus * one_minus * one_minus * one_minus * one_minus;
      scale_accum += (1.0f - fc) * g_vis;
      bias_accum += fc * g_vis;
    }
  }

  const f32 inv_count = 1.0f / static_cast<f32>(kSampleCount);
  return glm::vec2{std::clamp(scale_accum * inv_count, 0.0f, 1.0f),
                   std::clamp(bias_accum * inv_count, 0.0f, 1.0f)};
}

/* Evaluates linear HDR sky + Mie glow + solar disc + lower-hemisphere ground
 * bounce matching sky_dome.slang. */
[[nodiscard]] glm::vec3 EvalProceduralSkyRadiance(const ProceduralSkyIblDesc &desc,
                                                  const glm::vec3 &sun_dir,
                                                  const glm::vec3 &dir) noexcept {
  const f32 elev = dir.y;
  const f32 horizon_t = std::pow(1.0f - std::clamp(elev, 0.0f, 1.0f), 2.5f);
  glm::vec3 sky = glm::mix(desc.sky_zenith, desc.sky_horizon, horizon_t);
  const f32 haze_band = std::exp(-std::abs(elev) * 14.0f);
  sky += desc.sky_horizon * (haze_band * 0.22f);

  const f32 sun_cos = std::max(glm::dot(dir, sun_dir), 0.0f);
  const f32 mie_wide = std::pow(sun_cos, 6.0f) * 0.35f;
  const f32 mie_tight = std::pow(sun_cos, 48.0f) * 0.60f;
  const glm::vec3 mie_tint = desc.sun_color;
  const f32 above_hor = Smoothstep(-0.06f, 0.12f, elev);
  sky += mie_tint * ((mie_wide + mie_tight) * above_hor);

  const f32 sun_disc = Smoothstep(0.996f, 0.9995f, sun_cos);
  const f32 sun_corona = std::pow(sun_cos, 256.0f) * 2.0f + std::pow(sun_cos, 24.0f) * 0.16f;
  const f32 disc_mask = Smoothstep(-0.02f, 0.03f, elev);
  sky += desc.sun_color * ((sun_disc * 6.0f + sun_corona) * disc_mask);

  const glm::vec3 ground =
      glm::mix(desc.sky_horizon * 0.55f, desc.ground_color, std::clamp(-elev * 3.5f, 0.0f, 1.0f));
  return glm::mix(ground, sky, Smoothstep(-0.03f, 0.015f, elev));
}

[[nodiscard]] glm::vec3 PrefilterSkySpecular(const ProceduralSkyIblDesc &desc,
                                             const glm::vec3 &sun_dir, const glm::vec3 &r_dir,
                                             f32 roughness) noexcept {
  if (roughness <= 0.01f) {
    return EvalProceduralSkyRadiance(desc, sun_dir, r_dir);
  }

  glm::vec3 t{1.0f, 0.0f, 0.0f};
  glm::vec3 b{0.0f, 0.0f, 1.0f};
  BuildTangentBasis(r_dir, t, b);

  constexpr u32 kSampleCount = 48u;
  glm::vec3 accum{0.0f};
  f32 total_weight = 0.0f;

  for (u32 i = 0u; i < kSampleCount; ++i) {
    const glm::vec2 xi = Hammersley(i, kSampleCount);
    const glm::vec3 h = ImportanceSampleGGX(xi, r_dir, t, b, roughness);
    const glm::vec3 l = SafeNormalize(2.0f * glm::dot(r_dir, h) * h - r_dir, r_dir);
    const f32 ndotl = std::max(glm::dot(r_dir, l), 0.0f);
    if (ndotl > 0.0f) {
      accum += EvalProceduralSkyRadiance(desc, sun_dir, l) * ndotl;
      total_weight += ndotl;
    }
  }

  if (total_weight <= 1e-6f) {
    return EvalProceduralSkyRadiance(desc, sun_dir, r_dir);
  }
  return accum / total_weight;
}

/* Computes cosine-weighted hemisphere average radiance (irradiance / pi) for
 * diffuse IBL stored in the coarsest cubemap mip level. */
[[nodiscard]] glm::vec3 ConvolveSkyIrradiance(const ProceduralSkyIblDesc &desc,
                                              const glm::vec3 &sun_dir,
                                              const glm::vec3 &n) noexcept {
  glm::vec3 t{1.0f, 0.0f, 0.0f};
  glm::vec3 b{0.0f, 0.0f, 1.0f};
  BuildTangentBasis(n, t, b);

  constexpr u32 kSampleCount = 64u;
  glm::vec3 accum{0.0f};

  for (u32 i = 0u; i < kSampleCount; ++i) {
    const glm::vec2 xi = Hammersley(i, kSampleCount);
    const f32 phi = 2.0f * kPi * xi.x;
    const f32 sin_theta = std::sqrt(std::max(xi.y, 0.0f));
    const f32 cos_theta = std::sqrt(std::max(1.0f - xi.y, 0.0f));
    const glm::vec3 l = SafeNormalize(
        t * (std::cos(phi) * sin_theta) + b * (std::sin(phi) * sin_theta) + n * cos_theta, n);
    accum += EvalProceduralSkyRadiance(desc, sun_dir, l);
  }

  return accum / static_cast<f32>(kSampleCount);
}

} /* namespace */

Result<GpuTexture2D> UploadTexture2D(rhi::RhiDevice &device, StagingUploader &uploader,
                                     rhi::CommandEncoder &enc, u32 width, u32 height,
                                     std::span<const u8> rgba8, rhi::Format format,
                                     bool generate_mips) {
  if (width == 0u || height == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UploadTexture2D: width and height must be non-zero",
    });
  }

  const u64 expected_bytes = static_cast<u64>(width) * static_cast<u64>(height) * 4ull;
  if (static_cast<u64>(rgba8.size()) < expected_bytes) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UploadTexture2D: RGBA8 span smaller than width * height * 4",
    });
  }

  const bool is_srgb = IsSrgbTextureFormat(format);
  std::vector<assets::MipLevel> mips;
  u32 mip_count = 1u;
  if (generate_mips) {
    assets::DecodedImage base{};
    base.width = width;
    base.height = height;
    base.channels = 4u;
    base.pixels.assign(rgba8.begin(), rgba8.begin() + static_cast<ptrdiff_t>(expected_bytes));
    mips = assets::GenerateMipChainRgba8(base, is_srgb);
    if (mips.empty()) {
      return std::unexpected(Error{
          ErrorCategory::InvalidArgument,
          "UploadTexture2D: failed to generate mip chain",
      });
    }
    mip_count = static_cast<u32>(mips.size());
  }

  rhi::TextureDesc desc{};
  desc.format = format;
  desc.width = width;
  desc.height = height;
  desc.mip_levels = mip_count;
  desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination;

  auto tex_res = device.CreateTexture(desc);
  if (!tex_res) {
    return std::unexpected(tex_res.error());
  }
  const rhi::TextureHandle tex = *tex_res;

  if (auto bar_res =
          TransitionColorTexture(enc, tex, {rhi::PipelineStage::None, rhi::AccessFlags::None},
                                 {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
                                 rhi::ImageLayout::Undefined, rhi::ImageLayout::TransferDestination,
                                 0u, mip_count, 0u, 1u);
      !bar_res) {
    (void)device.Destroy(tex);
    return std::unexpected(bar_res.error());
  }

  if (generate_mips) {
    for (u32 m = 0u; m < mip_count; ++m) {
      const assets::MipLevel &mip = mips[m];
      if (auto up_res =
              uploader.StageTexture2DUpload(enc, tex, mip.width, mip.height, m, mip.pixels);
          !up_res) {
        (void)device.Destroy(tex);
        return std::unexpected(up_res.error());
      }
    }
  } else {
    if (auto up_res = uploader.StageTexture2DUpload(
            enc, tex, width, height, 0u, rgba8.subspan(0u, static_cast<size_t>(expected_bytes)));
        !up_res) {
      (void)device.Destroy(tex);
      return std::unexpected(up_res.error());
    }
  }

  if (auto bar_res = TransitionColorTexture(
          enc, tex, {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
          {SampledShaderStages(device), rhi::AccessFlags::ShaderRead},
          rhi::ImageLayout::TransferDestination, rhi::ImageLayout::ShaderReadOnly, 0u, mip_count,
          0u, 1u);
      !bar_res) {
    (void)device.Destroy(tex);
    return std::unexpected(bar_res.error());
  }

  (void)enc.UseResource(tex);

  auto slot_res = device.GetBindlessIndex(tex, rhi::DescriptorTable::SampledImage);
  if (!slot_res) {
    (void)device.Destroy(tex);
    return std::unexpected(slot_res.error());
  }

  GpuTexture2D out{};
  out.texture = tex;
  out.srgb = IsSrgbTextureFormat(format);
  out.bindless_slot = *slot_res;
  out.width = width;
  out.height = height;
  out.mip_levels = mip_count;
  return out;
}

namespace {

[[nodiscard]] u32 CompressedBlockBytes(rhi::Format format) noexcept {
  switch (format) {
  case rhi::Format::BC1_UNORM:
  case rhi::Format::BC1_UNORM_SRGB:
  case rhi::Format::BC4_UNORM:
  case rhi::Format::BC4_SNORM:
    return 8u;
  case rhi::Format::BC3_UNORM:
  case rhi::Format::BC3_UNORM_SRGB:
  case rhi::Format::BC5_UNORM:
  case rhi::Format::BC5_SNORM:
  case rhi::Format::BC7_UNORM:
  case rhi::Format::BC7_UNORM_SRGB:
    return 16u;
  default:
    return 0u;
  }
}

/* Texel extent and byte size of one copy block; uncompressed formats use 1x1 blocks. */
struct BlockLayout {
  u32 extent;
  u32 bytes;
};

/* Creates the texture, stages one level per span, leaves it in ShaderReadOnly and returns it with
 * its bindless slot. */
[[nodiscard]] Result<GpuTexture2D>
UploadTextureLevels(rhi::RhiDevice &device, StagingUploader &uploader, rhi::CommandEncoder &enc,
                    u32 width, u32 height, rhi::Format format, BlockLayout block,
                    std::span<const std::span<const u8>> mip_data) {
  const u32 mip_count = static_cast<u32>(mip_data.size());
  for (u32 m = 0u; m < mip_count; ++m) {
    const u32 mw = std::max(1u, width >> m);
    const u32 mh = std::max(1u, height >> m);
    const u64 blocks_x = static_cast<u64>((mw + block.extent - 1u) / block.extent);
    const u64 blocks_y = static_cast<u64>((mh + block.extent - 1u) / block.extent);
    const u64 expected_bytes = blocks_x * blocks_y * static_cast<u64>(block.bytes);
    if (static_cast<u64>(mip_data[m].size()) < expected_bytes) {
      return std::unexpected(Error{
          ErrorCategory::InvalidArgument,
          "Texture upload: mip span smaller than its footprint",
      });
    }
  }

  rhi::TextureDesc desc{};
  desc.format = format;
  desc.width = width;
  desc.height = height;
  desc.mip_levels = mip_count;
  desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination;

  auto tex_res = device.CreateTexture(desc);
  if (!tex_res) {
    return std::unexpected(tex_res.error());
  }
  const rhi::TextureHandle tex = *tex_res;

  if (auto bar_res =
          TransitionColorTexture(enc, tex, {rhi::PipelineStage::None, rhi::AccessFlags::None},
                                 {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
                                 rhi::ImageLayout::Undefined, rhi::ImageLayout::TransferDestination,
                                 0u, mip_count, 0u, 1u);
      !bar_res) {
    (void)device.Destroy(tex);
    return std::unexpected(bar_res.error());
  }

  for (u32 m = 0u; m < mip_count; ++m) {
    const u32 mw = std::max(1u, width >> m);
    const u32 mh = std::max(1u, height >> m);
    const u64 blocks_x = static_cast<u64>((mw + block.extent - 1u) / block.extent);
    const u64 blocks_y = static_cast<u64>((mh + block.extent - 1u) / block.extent);
    const u64 expected_bytes = blocks_x * blocks_y * static_cast<u64>(block.bytes);
    if (auto up_res = uploader.StageTextureUpload(
            enc, tex, mw, mh, m, 0u, expected_bytes,
            mip_data[m].subspan(0u, static_cast<size_t>(expected_bytes)));
        !up_res) {
      (void)device.Destroy(tex);
      return std::unexpected(up_res.error());
    }
  }

  if (auto bar_res = TransitionColorTexture(
          enc, tex, {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
          {SampledShaderStages(device), rhi::AccessFlags::ShaderRead},
          rhi::ImageLayout::TransferDestination, rhi::ImageLayout::ShaderReadOnly, 0u, mip_count,
          0u, 1u);
      !bar_res) {
    (void)device.Destroy(tex);
    return std::unexpected(bar_res.error());
  }

  (void)enc.UseResource(tex);

  auto slot_res = device.GetBindlessIndex(tex, rhi::DescriptorTable::SampledImage);
  if (!slot_res) {
    (void)device.Destroy(tex);
    return std::unexpected(slot_res.error());
  }

  GpuTexture2D out{};
  out.texture = tex;
  out.srgb = IsSrgbTextureFormat(format);
  out.bindless_slot = *slot_res;
  out.width = width;
  out.height = height;
  out.mip_levels = mip_count;
  return out;
}

} /* namespace */

Result<GpuTexture2D> UploadTexture2DCompressed(rhi::RhiDevice &device, StagingUploader &uploader,
                                               rhi::CommandEncoder &enc, u32 width, u32 height,
                                               rhi::Format format,
                                               std::span<const std::span<const u8>> mip_data) {
  if (width == 0u || height == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UploadTexture2DCompressed: width and height must be non-zero",
    });
  }
  if (mip_data.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UploadTexture2DCompressed: mip_data must contain at least one mip level",
    });
  }

  const u32 block_bytes = CompressedBlockBytes(format);
  if (block_bytes == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UploadTexture2DCompressed: format must be BC1/BC3/BC4/BC5/BC7",
    });
  }

  return UploadTextureLevels(device, uploader, enc, width, height, format, {4u, block_bytes},
                             mip_data);
}

Result<GpuTexture2D> UploadDecodedTexture2D(rhi::RhiDevice &device, StagingUploader &uploader,
                                            rhi::CommandEncoder &enc,
                                            const assets::DecodedTexture &texture) {
  if (texture.layers != 1u || texture.faces != 1u || texture.mips.empty()) {
    return std::unexpected(
        Error{ErrorCategory::UnsupportedFormat, "Texture upload: not a single 2D texture"});
  }

  rhi::Format format = rhi::Format::UNKNOWN;
  BlockLayout block{4u, 16u};
  switch (texture.format) {
  case assets::TextureFormat::Rgba8Unorm:
    format = rhi::Format::R8G8B8A8_UNORM;
    block = {1u, 4u};
    break;
  case assets::TextureFormat::Rgba8Srgb:
    format = rhi::Format::R8G8B8A8_UNORM_SRGB;
    block = {1u, 4u};
    break;
  case assets::TextureFormat::Bgra8Unorm:
    format = rhi::Format::B8G8R8A8_UNORM;
    block = {1u, 4u};
    break;
  case assets::TextureFormat::Bgra8Srgb:
    format = rhi::Format::B8G8R8A8_UNORM_SRGB;
    block = {1u, 4u};
    break;
  case assets::TextureFormat::Bc1Unorm:
    format = rhi::Format::BC1_UNORM;
    block.bytes = 8u;
    break;
  case assets::TextureFormat::Bc1Srgb:
    format = rhi::Format::BC1_UNORM_SRGB;
    block.bytes = 8u;
    break;
  case assets::TextureFormat::Bc3Unorm:
    format = rhi::Format::BC3_UNORM;
    break;
  case assets::TextureFormat::Bc3Srgb:
    format = rhi::Format::BC3_UNORM_SRGB;
    break;
  case assets::TextureFormat::Bc4Unorm:
    format = rhi::Format::BC4_UNORM;
    block.bytes = 8u;
    break;
  case assets::TextureFormat::Bc5Unorm:
    format = rhi::Format::BC5_UNORM;
    break;
  case assets::TextureFormat::Bc7Unorm:
    format = rhi::Format::BC7_UNORM;
    break;
  case assets::TextureFormat::Bc7Srgb:
    format = rhi::Format::BC7_UNORM_SRGB;
    break;
  case assets::TextureFormat::Unknown:
    return std::unexpected(
        Error{ErrorCategory::UnsupportedFormat, "Texture upload: unknown texture format"});
  }

  if (block.extent == 1u && texture.mips.size() == 1u) {
    return UploadTexture2D(device, uploader, enc, texture.width, texture.height,
                           texture.mips[0].data, format, true);
  }

  std::vector<std::span<const u8>> levels;
  levels.reserve(texture.mips.size());
  for (const assets::TextureMipLevel &mip : texture.mips) {
    levels.emplace_back(mip.data);
  }
  return UploadTextureLevels(device, uploader, enc, texture.width, texture.height, format, block,
                             levels);
}

Result<GpuTexture2D> LoadTexture2D(rhi::RhiDevice &device, StagingUploader &uploader,
                                   rhi::CommandEncoder &enc, const Assets &assets,
                                   std::string_view path, bool srgb) {
  const auto bytes = assets.ReadBytes(path);
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  auto decoded = assets::DecodeTextureFromMemory(*bytes, srgb);
  if (!decoded) {
    return std::unexpected(std::move(decoded).error().WithContext(path));
  }
  auto uploaded = UploadDecodedTexture2D(device, uploader, enc, *decoded);
  if (!uploaded) {
    return std::unexpected(std::move(uploaded).error().WithContext(path));
  }
  return uploaded;
}

VoidResult UpdateTexture2D(rhi::RhiDevice &device, StagingUploader &uploader,
                           rhi::CommandEncoder &enc, const GpuTexture2D &target,
                           std::span<const u8> rgba8, bool generate_mips) {
  (void)device;
  if (!target.texture || target.width == 0u || target.height == 0u || target.mip_levels == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UpdateTexture2D: target GpuTexture2D must be valid with non-zero dimensions",
    });
  }

  const u64 expected_bytes =
      static_cast<u64>(target.width) * static_cast<u64>(target.height) * 4ull;
  if (static_cast<u64>(rgba8.size()) < expected_bytes) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UpdateTexture2D: RGBA8 span smaller than width * height * 4",
    });
  }

  std::vector<assets::MipLevel> mips;
  u32 upload_mips = 1u;
  if (generate_mips && target.mip_levels > 1u) {
    assets::DecodedImage base{};
    base.width = target.width;
    base.height = target.height;
    base.channels = 4u;
    base.pixels.assign(rgba8.begin(), rgba8.begin() + static_cast<ptrdiff_t>(expected_bytes));
    mips = assets::GenerateMipChainRgba8(base, target.srgb);
    if (mips.empty()) {
      return std::unexpected(Error{
          ErrorCategory::InvalidArgument,
          "UpdateTexture2D: failed to generate mip chain",
      });
    }
    upload_mips = std::min(target.mip_levels, static_cast<u32>(mips.size()));
  }

  if (auto bar_res = TransitionColorTexture(
          enc, target.texture, {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
          {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
          rhi::ImageLayout::ShaderReadOnly, rhi::ImageLayout::TransferDestination, 0u, upload_mips,
          0u, 1u);
      !bar_res) {
    return std::unexpected(bar_res.error());
  }

  if (upload_mips > 1u) {
    for (u32 m = 0u; m < upload_mips; ++m) {
      const assets::MipLevel &mip = mips[m];
      if (auto up_res = uploader.StageTexture2DUpload(enc, target.texture, mip.width, mip.height, m,
                                                      mip.pixels);
          !up_res) {
        return std::unexpected(up_res.error());
      }
    }
  } else {
    if (auto up_res =
            uploader.StageTexture2DUpload(enc, target.texture, target.width, target.height, 0u,
                                          rgba8.subspan(0u, static_cast<size_t>(expected_bytes)));
        !up_res) {
      return std::unexpected(up_res.error());
    }
  }

  if (auto bar_res = TransitionColorTexture(
          enc, target.texture, {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
          {SampledShaderStages(device), rhi::AccessFlags::ShaderRead},
          rhi::ImageLayout::TransferDestination, rhi::ImageLayout::ShaderReadOnly, 0u, upload_mips,
          0u, 1u);
      !bar_res) {
    return std::unexpected(bar_res.error());
  }

  (void)enc.UseResource(target.texture);
  return {};
}

Result<GpuCubemap> UploadCubemapRgba16F(rhi::RhiDevice &device, StagingUploader &uploader,
                                        rhi::CommandEncoder &enc, u32 size, u32 mip_levels,
                                        std::span<const std::span<const u16>> face_mip_rgba16f) {
  if (size == 0u || mip_levels == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UploadCubemapRgba16F: size and mip_levels must be non-zero",
    });
  }

  const u32 max_mips = static_cast<u32>(std::bit_width(size));
  if (mip_levels > max_mips) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UploadCubemapRgba16F: mip_levels exceeds maximum for cubemap size",
    });
  }

  constexpr u32 kFaceCount = 6u;
  if (face_mip_rgba16f.size() !=
      static_cast<size_t>(kFaceCount) * static_cast<size_t>(mip_levels)) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "UploadCubemapRgba16F: expected 6 * mip_levels face-mip spans",
    });
  }

  for (u32 face = 0u; face < kFaceCount; ++face) {
    for (u32 m = 0u; m < mip_levels; ++m) {
      const u32 mip_dim = std::max(size >> m, 1u);
      const size_t expected_halfs =
          static_cast<size_t>(mip_dim) * static_cast<size_t>(mip_dim) * 4u;
      const size_t span_idx = static_cast<size_t>(face) * static_cast<size_t>(mip_levels) + m;
      if (face_mip_rgba16f[span_idx].size() < expected_halfs) {
        return std::unexpected(Error{
            ErrorCategory::InvalidArgument,
            "UploadCubemapRgba16F: face-mip span smaller than mip_dim^2 * 4",
        });
      }
    }
  }

  rhi::TextureDesc desc{};
  desc.format = rhi::Format::R16G16B16A16_FLOAT;
  desc.width = size;
  desc.height = size;
  desc.depth = 1u;
  desc.mip_levels = mip_levels;
  desc.array_layers = kFaceCount;
  desc.samples = 1u;
  desc.cube = true;
  desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination;
  desc.debug_name = "EnvCubemapRGBA16F";

  auto tex_res = device.CreateTexture(desc);
  if (!tex_res) {
    return std::unexpected(tex_res.error());
  }
  const rhi::TextureHandle tex = *tex_res;

  if (auto bar_res =
          TransitionColorTexture(enc, tex, {rhi::PipelineStage::None, rhi::AccessFlags::None},
                                 {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
                                 rhi::ImageLayout::Undefined, rhi::ImageLayout::TransferDestination,
                                 0u, mip_levels, 0u, kFaceCount);
      !bar_res) {
    (void)device.Destroy(tex);
    return std::unexpected(bar_res.error());
  }

  for (u32 face = 0u; face < kFaceCount; ++face) {
    for (u32 m = 0u; m < mip_levels; ++m) {
      const u32 mip_dim = std::max(size >> m, 1u);
      const u64 byte_size =
          static_cast<u64>(mip_dim) * static_cast<u64>(mip_dim) * 4ull * sizeof(u16);
      const size_t span_idx = static_cast<size_t>(face) * static_cast<size_t>(mip_levels) + m;
      const std::span<const u16> half_data = face_mip_rgba16f[span_idx];
      const std::span<const u8> raw_bytes(reinterpret_cast<const u8 *>(half_data.data()),
                                          static_cast<size_t>(byte_size));
      if (auto up_res = uploader.StageTextureUpload(enc, tex, mip_dim, mip_dim, m, face, byte_size,
                                                    raw_bytes);
          !up_res) {
        (void)device.Destroy(tex);
        return std::unexpected(up_res.error());
      }
    }
  }

  if (auto bar_res = TransitionColorTexture(
          enc, tex, {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
          {SampledShaderStages(device), rhi::AccessFlags::ShaderRead},
          rhi::ImageLayout::TransferDestination, rhi::ImageLayout::ShaderReadOnly, 0u, mip_levels,
          0u, kFaceCount);
      !bar_res) {
    (void)device.Destroy(tex);
    return std::unexpected(bar_res.error());
  }

  (void)enc.UseResource(tex);

  auto slot_res = device.GetBindlessIndex(tex, rhi::DescriptorTable::SampledImage);
  if (!slot_res) {
    (void)device.Destroy(tex);
    return std::unexpected(slot_res.error());
  }

  GpuCubemap out{};
  out.texture = tex;
  out.bindless_slot = *slot_res;
  out.size = size;
  out.mip_levels = mip_levels;
  return out;
}

Result<ProceduralIblResources> GenerateProceduralSkyIbl(rhi::RhiDevice &device,
                                                        StagingUploader &uploader,
                                                        rhi::CommandEncoder &enc,
                                                        const ProceduralSkyIblDesc &desc) {
  const u32 cube_size = std::max(desc.cubemap_size, 4u);
  const u32 lut_size = std::max(desc.brdf_lut_size, 16u);
  const u32 mip_levels = std::max(1u, std::min(static_cast<u32>(std::bit_width(cube_size)), 6u));
  const glm::vec3 sun_dir = SafeNormalize(desc.sun_dir, glm::vec3{0.45f, 0.72f, 0.52f});

  constexpr u32 kFaceCount = 6u;
  const size_t total_slices = static_cast<size_t>(kFaceCount) * static_cast<size_t>(mip_levels);
  std::vector<std::vector<u16>> face_mip_storage(total_slices);
  std::vector<std::span<const u16>> face_mip_spans(total_slices);

  for (u32 face = 0u; face < kFaceCount; ++face) {
    for (u32 m = 0u; m < mip_levels; ++m) {
      const u32 mip_dim = std::max(cube_size >> m, 1u);
      const f32 inv_dim = 1.0f / static_cast<f32>(mip_dim);
      const f32 roughness =
          (mip_levels > 1u) ? (static_cast<f32>(m) / static_cast<f32>(mip_levels - 1u)) : 0.0f;
      const bool is_irradiance_mip = (mip_levels > 1u) && (m == mip_levels - 1u);

      const size_t slice_idx = static_cast<size_t>(face) * static_cast<size_t>(mip_levels) + m;
      std::vector<u16> &buf = face_mip_storage[slice_idx];
      buf.resize(static_cast<size_t>(mip_dim) * static_cast<size_t>(mip_dim) * 4u);

      for (u32 y = 0u; y < mip_dim; ++y) {
        const f32 v = (static_cast<f32>(y) + 0.5f) * inv_dim * 2.0f - 1.0f;
        for (u32 x = 0u; x < mip_dim; ++x) {
          const f32 u = (static_cast<f32>(x) + 0.5f) * inv_dim * 2.0f - 1.0f;
          const glm::vec3 dir = CubemapFaceDirection(face, u, v);
          const glm::vec3 radiance = is_irradiance_mip
                                         ? ConvolveSkyIrradiance(desc, sun_dir, dir)
                                         : PrefilterSkySpecular(desc, sun_dir, dir, roughness);

          const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(mip_dim) + x) * 4u;
          buf[idx + 0u] = FloatToHalf(std::max(radiance.r, 0.0f));
          buf[idx + 1u] = FloatToHalf(std::max(radiance.g, 0.0f));
          buf[idx + 2u] = FloatToHalf(std::max(radiance.b, 0.0f));
          buf[idx + 3u] = FloatToHalf(1.0f);
        }
      }
      face_mip_spans[slice_idx] = buf;
    }
  }

  auto cube_res =
      UploadCubemapRgba16F(device, uploader, enc, cube_size, mip_levels, face_mip_spans);
  if (!cube_res) {
    return std::unexpected(cube_res.error());
  }

  ProceduralIblResources out{};
  out.env_cubemap = *cube_res;

  /* Generate 2D GGX split-sum BRDF LUT (R = scale, G = bias) in R16G16F. */
  std::vector<u16> brdf_halfs(static_cast<size_t>(lut_size) * static_cast<size_t>(lut_size) * 2u);
  const f32 inv_lut = 1.0f / static_cast<f32>(lut_size);
  for (u32 y = 0u; y < lut_size; ++y) {
    const f32 roughness = (static_cast<f32>(y) + 0.5f) * inv_lut;
    for (u32 x = 0u; x < lut_size; ++x) {
      const f32 ndotv = (static_cast<f32>(x) + 0.5f) * inv_lut;
      const glm::vec2 brdf = IntegrateBrdfTexel(ndotv, roughness);
      const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(lut_size) + x) * 2u;
      brdf_halfs[idx + 0u] = FloatToHalf(brdf.x);
      brdf_halfs[idx + 1u] = FloatToHalf(brdf.y);
    }
  }

  rhi::TextureDesc lut_desc{};
  lut_desc.format = rhi::Format::R16G16_FLOAT;
  lut_desc.width = lut_size;
  lut_desc.height = lut_size;
  lut_desc.mip_levels = 1u;
  lut_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination;
  lut_desc.debug_name = "BrdfLutRG16F";

  auto lut_tex_res = device.CreateTexture(lut_desc);
  if (!lut_tex_res) {
    DestroyProceduralIbl(device, out);
    return std::unexpected(lut_tex_res.error());
  }
  const rhi::TextureHandle lut_tex = *lut_tex_res;

  if (auto bar_res = TransitionColorTexture(
          enc, lut_tex, {rhi::PipelineStage::None, rhi::AccessFlags::None},
          {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
          rhi::ImageLayout::Undefined, rhi::ImageLayout::TransferDestination, 0u, 1u, 0u, 1u);
      !bar_res) {
    (void)device.Destroy(lut_tex);
    DestroyProceduralIbl(device, out);
    return std::unexpected(bar_res.error());
  }

  const u64 lut_bytes =
      static_cast<u64>(lut_size) * static_cast<u64>(lut_size) * 2ull * sizeof(u16);
  const std::span<const u8> lut_raw(reinterpret_cast<const u8 *>(brdf_halfs.data()),
                                    static_cast<size_t>(lut_bytes));
  if (auto up_res =
          uploader.StageTextureUpload(enc, lut_tex, lut_size, lut_size, 0u, 0u, lut_bytes, lut_raw);
      !up_res) {
    (void)device.Destroy(lut_tex);
    DestroyProceduralIbl(device, out);
    return std::unexpected(up_res.error());
  }

  if (auto bar_res = TransitionColorTexture(
          enc, lut_tex, {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
          {SampledShaderStages(device), rhi::AccessFlags::ShaderRead},
          rhi::ImageLayout::TransferDestination, rhi::ImageLayout::ShaderReadOnly, 0u, 1u, 0u, 1u);
      !bar_res) {
    (void)device.Destroy(lut_tex);
    DestroyProceduralIbl(device, out);
    return std::unexpected(bar_res.error());
  }

  (void)enc.UseResource(lut_tex);

  auto lut_slot_res = device.GetBindlessIndex(lut_tex, rhi::DescriptorTable::SampledImage);
  if (!lut_slot_res) {
    (void)device.Destroy(lut_tex);
    DestroyProceduralIbl(device, out);
    return std::unexpected(lut_slot_res.error());
  }

  out.brdf_lut.texture = lut_tex;
  out.brdf_lut.bindless_slot = *lut_slot_res;
  out.brdf_lut.width = lut_size;
  out.brdf_lut.height = lut_size;
  out.brdf_lut.mip_levels = 1u;

  auto samp_res = CreateLinearClampSampler(device);
  if (!samp_res) {
    DestroyProceduralIbl(device, out);
    return std::unexpected(samp_res.error());
  }
  out.sampler = *samp_res;
  (void)enc.UseResource(out.sampler);

  auto samp_slot_res = device.GetBindlessIndex(out.sampler, rhi::DescriptorTable::Sampler);
  if (!samp_slot_res) {
    DestroyProceduralIbl(device, out);
    return std::unexpected(samp_slot_res.error());
  }
  out.sampler_bindless = *samp_slot_res;

  return out;
}

void DestroyTexture2D(rhi::RhiDevice &device, GpuTexture2D &tex) noexcept {
  if (tex.texture) {
    (void)device.Destroy(tex.texture);
  }
  tex = GpuTexture2D{};
}

void DestroyCubemap(rhi::RhiDevice &device, GpuCubemap &cube) noexcept {
  if (cube.texture) {
    (void)device.Destroy(cube.texture);
  }
  cube = GpuCubemap{};
}

void DestroyProceduralIbl(rhi::RhiDevice &device, ProceduralIblResources &ibl) noexcept {
  DestroyCubemap(device, ibl.env_cubemap);
  DestroyTexture2D(device, ibl.brdf_lut);
  if (ibl.sampler) {
    (void)device.Destroy(ibl.sampler);
  }
  ibl = ProceduralIblResources{};
}

Result<rhi::SamplerHandle> CreateLinearRepeatSampler(rhi::RhiDevice &device, f32 max_anisotropy) {
  const auto caps = device.GetCaps();
  rhi::SamplerDesc desc{};
  const f32 cap = caps.sampler_anisotropy ? std::min(16.0f, caps.max_sampler_anisotropy) : 1.0f;
  const f32 clamped_aniso = std::clamp(max_anisotropy, 1.0f, std::max(cap, 1.0f));
  desc.filter = (clamped_aniso > 1.0f) ? rhi::FilterMode::ANISOTROPIC : rhi::FilterMode::TRILINEAR;
  desc.max_anisotropy = static_cast<u32>(std::lround(clamped_aniso));
  desc.address_u = rhi::TextureAddressMode::WRAP;
  desc.address_v = rhi::TextureAddressMode::WRAP;
  desc.address_w = rhi::TextureAddressMode::WRAP;
  desc.comparison = rhi::ComparisonFunc::NEVER;
  desc.min_lod = 0.0f;
  desc.max_lod = 1000.0f;
  return device.CreateSampler(desc);
}

Result<rhi::SamplerHandle> CreateLinearClampSampler(rhi::RhiDevice &device) {
  rhi::SamplerDesc desc{};
  desc.filter = rhi::FilterMode::TRILINEAR;
  desc.max_anisotropy = 1u;
  desc.address_u = rhi::TextureAddressMode::CLAMP;
  desc.address_v = rhi::TextureAddressMode::CLAMP;
  desc.address_w = rhi::TextureAddressMode::CLAMP;
  desc.comparison = rhi::ComparisonFunc::NEVER;
  desc.min_lod = 0.0f;
  desc.max_lod = 1000.0f;
  return device.CreateSampler(desc);
}

} /* namespace mosaic::gfx */
