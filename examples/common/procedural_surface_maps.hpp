#pragma once

/* Sample-only procedural PBR surface generators (moved out of engine core so
   engine graphics stays game- and art-direction-independent). */

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic::sample_assets {

struct ProceduralPbrMaps {
  u32 width = 0u;
  u32 height = 0u;
  std::vector<u8> albedo_rgba8;
  std::vector<u8> normal_rgba8;
  std::vector<u8> orm_rgba8;
};

namespace detail {

[[nodiscard]] inline u8 FloatToUnorm8(f32 v) noexcept {
  const f32 clamped = std::clamp(v, 0.0f, 1.0f);
  return static_cast<u8>(std::lround(clamped * 255.0f));
}

[[nodiscard]] inline f32 Smoothstep(f32 edge0, f32 edge1, f32 x) noexcept {
  const f32 denom = edge1 - edge0;
  if (std::abs(denom) <= 1e-8f) {
    return (x >= edge1) ? 1.0f : 0.0f;
  }
  const f32 t = std::clamp((x - edge0) / denom, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] inline u32 HashU32(u32 x) noexcept {
  x ^= x >> 16u;
  x *= 0x7feb352du;
  x ^= x >> 15u;
  x *= 0x846ca68bu;
  x ^= x >> 16u;
  return x;
}

[[nodiscard]] inline f32 Hash2D(u32 x, u32 y, u32 seed) noexcept {
  const u32 h = HashU32(x * 374761393u + y * 668265263u + seed * 1442695041u);
  return static_cast<f32>(h & 0x00FFFFFFu) / static_cast<f32>(0x01000000u);
}

[[nodiscard]] inline f32 TileableValueNoise(f32 u, f32 v, u32 period, u32 seed) noexcept {
  const f32 p = static_cast<f32>(period);
  const f32 sx = u * p;
  const f32 sy = v * p;
  const i32 ix = static_cast<i32>(std::floor(sx));
  const i32 iy = static_cast<i32>(std::floor(sy));
  const f32 fx = sx - static_cast<f32>(ix);
  const f32 fy = sy - static_cast<f32>(iy);

  const f32 tx = fx * fx * (3.0f - 2.0f * fx);
  const f32 ty = fy * fy * (3.0f - 2.0f * fy);

  const u32 x0 = static_cast<u32>((ix % static_cast<i32>(period) + static_cast<i32>(period)) %
                                  static_cast<i32>(period));
  const u32 y0 = static_cast<u32>((iy % static_cast<i32>(period) + static_cast<i32>(period)) %
                                  static_cast<i32>(period));
  const u32 x1 = (x0 + 1u) % period;
  const u32 y1 = (y0 + 1u) % period;

  const f32 n00 = Hash2D(x0, y0, seed);
  const f32 n10 = Hash2D(x1, y0, seed);
  const f32 n01 = Hash2D(x0, y1, seed);
  const f32 n11 = Hash2D(x1, y1, seed);

  const f32 nx0 = n00 + (n10 - n00) * tx;
  const f32 nx1 = n01 + (n11 - n01) * tx;
  return nx0 + (nx1 - nx0) * ty;
}

[[nodiscard]] inline f32 TileableFbm(f32 u, f32 v, u32 base_period, u32 seed) noexcept {
  f32 sum = 0.0f;
  f32 amp = 0.5f;
  f32 norm = 0.0f;
  u32 period = base_period;
  for (u32 oct = 0u; oct < 4u; ++oct) {
    sum += amp * TileableValueNoise(u, v, period, seed + oct * 31u);
    norm += amp;
    amp *= 0.5f;
    period *= 2u;
  }
  return (norm > 0.0f) ? (sum / norm) : 0.0f;
}

inline void BuildNormalMapFromHeight(const std::vector<f32> &height, u32 dim, f32 strength,
                                     std::vector<u8> &out_rgba8) {
  out_rgba8.resize(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u);

  auto sample = [&](i32 x, i32 y) -> f32 {
    const u32 wx = static_cast<u32>((x % static_cast<i32>(dim) + static_cast<i32>(dim)) %
                                    static_cast<i32>(dim));
    const u32 wy = static_cast<u32>((y % static_cast<i32>(dim) + static_cast<i32>(dim)) %
                                    static_cast<i32>(dim));
    return height[static_cast<size_t>(wy) * static_cast<size_t>(dim) + wx];
  };

  for (u32 y = 0u; y < dim; ++y) {
    const i32 iy = static_cast<i32>(y);
    for (u32 x = 0u; x < dim; ++x) {
      const i32 ix = static_cast<i32>(x);
      const f32 tl = sample(ix - 1, iy - 1);
      const f32 tc = sample(ix, iy - 1);
      const f32 tr = sample(ix + 1, iy - 1);
      const f32 ml = sample(ix - 1, iy);
      const f32 mr = sample(ix + 1, iy);
      const f32 bl = sample(ix - 1, iy + 1);
      const f32 bc = sample(ix, iy + 1);
      const f32 br = sample(ix + 1, iy + 1);

      const f32 dx = (tr + 2.0f * mr + br) - (tl + 2.0f * ml + bl);
      const f32 dy = (bl + 2.0f * bc + br) - (tl + 2.0f * tc + tr);

      f32 nx = -dx * strength;
      f32 ny = -dy * strength;
      f32 nz = 1.0f;
      const f32 inv_len = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
      nx *= inv_len;
      ny *= inv_len;
      nz *= inv_len;

      const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(dim) + x) * 4u;
      out_rgba8[idx + 0u] = FloatToUnorm8(nx * 0.5f + 0.5f);
      out_rgba8[idx + 1u] = FloatToUnorm8(ny * 0.5f + 0.5f);
      out_rgba8[idx + 2u] = FloatToUnorm8(nz * 0.5f + 0.5f);
      out_rgba8[idx + 3u] = 255u;
    }
  }
}

} /* namespace detail */

[[nodiscard]] inline ProceduralPbrMaps GenerateGridSurfacePbrMaps(u32 size = 256u) {
  const u32 dim = std::max(size, 4u);
  const size_t pixel_count = static_cast<size_t>(dim) * static_cast<size_t>(dim);

  ProceduralPbrMaps maps{};
  maps.width = dim;
  maps.height = dim;
  maps.albedo_rgba8.resize(pixel_count * 4u);
  maps.orm_rgba8.resize(pixel_count * 4u);

  std::vector<f32> height(pixel_count, 0.0f);
  const f32 inv_dim = 1.0f / static_cast<f32>(dim);

  for (u32 y = 0u; y < dim; ++y) {
    const f32 v = (static_cast<f32>(y) + 0.5f) * inv_dim;
    for (u32 x = 0u; x < dim; ++x) {
      const f32 u = (static_cast<f32>(x) + 0.5f) * inv_dim;

      const f32 gx = u * 4.0f;
      const f32 gy = v * 4.0f;
      const u32 tx = static_cast<u32>(std::floor(gx)) & 3u;
      const u32 ty = static_cast<u32>(std::floor(gy)) & 3u;
      const f32 fx = gx - std::floor(gx);
      const f32 fy = gy - std::floor(gy);

      const f32 dist_edge = std::min(std::min(fx, 1.0f - fx), std::min(fy, 1.0f - fy));
      const f32 major_dist = std::min(std::min(u, 1.0f - u), std::min(v, 1.0f - v));

      const f32 minor_bevel = detail::Smoothstep(0.018f, 0.055f, dist_edge);
      const f32 major_bevel = detail::Smoothstep(0.008f, 0.025f, major_dist);
      const f32 seam_mask = minor_bevel * (0.45f + 0.55f * major_bevel);

      const f32 grain = detail::TileableFbm(u, v, 8u, 101u);
      const f32 fine = detail::TileableValueNoise(u, v, 32u, 211u);
      const f32 tile_tint = 0.94f + 0.12f * detail::Hash2D(tx, ty, 307u);

      const f32 h = seam_mask * 0.78f + grain * 0.14f + fine * 0.08f;
      const size_t p_idx = static_cast<size_t>(y) * static_cast<size_t>(dim) + x;
      height[p_idx] = h;

      const f32 base_luma =
          (0.46f + 0.16f * grain + 0.05f * fine) * tile_tint * (0.58f + 0.42f * seam_mask);
      const f32 r = std::clamp(base_luma * 1.01f, 0.0f, 1.0f);
      const f32 g = std::clamp(base_luma * 0.99f, 0.0f, 1.0f);
      const f32 b = std::clamp(base_luma * 0.96f, 0.0f, 1.0f);

      const f32 ao = std::clamp(0.45f + 0.55f * seam_mask, 0.0f, 1.0f);
      const f32 rough =
          std::clamp(0.66f + 0.22f * (1.0f - seam_mask) + 0.14f * (grain - 0.5f), 0.15f, 0.98f);
      const f32 metal = 0.0f;

      const size_t idx = p_idx * 4u;
      maps.albedo_rgba8[idx + 0u] = detail::FloatToUnorm8(r);
      maps.albedo_rgba8[idx + 1u] = detail::FloatToUnorm8(g);
      maps.albedo_rgba8[idx + 2u] = detail::FloatToUnorm8(b);
      maps.albedo_rgba8[idx + 3u] = 255u;

      maps.orm_rgba8[idx + 0u] = detail::FloatToUnorm8(ao);
      maps.orm_rgba8[idx + 1u] = detail::FloatToUnorm8(rough);
      maps.orm_rgba8[idx + 2u] = detail::FloatToUnorm8(metal);
      maps.orm_rgba8[idx + 3u] = 255u;
    }
  }

  detail::BuildNormalMapFromHeight(height, dim, 2.2f, maps.normal_rgba8);
  return maps;
}

[[nodiscard]] inline ProceduralPbrMaps GeneratePanelSurfacePbrMaps(u32 size = 256u) {
  const u32 dim = std::max(size, 4u);
  const size_t pixel_count = static_cast<size_t>(dim) * static_cast<size_t>(dim);

  ProceduralPbrMaps maps{};
  maps.width = dim;
  maps.height = dim;
  maps.albedo_rgba8.resize(pixel_count * 4u);
  maps.orm_rgba8.resize(pixel_count * 4u);

  std::vector<f32> height(pixel_count, 0.0f);
  const f32 inv_dim = 1.0f / static_cast<f32>(dim);

  constexpr std::array<std::array<f32, 2>, 4> kBoltCenters = {{
      {0.10f, 0.10f},
      {0.90f, 0.10f},
      {0.10f, 0.90f},
      {0.90f, 0.90f},
  }};

  for (u32 y = 0u; y < dim; ++y) {
    const f32 v = (static_cast<f32>(y) + 0.5f) * inv_dim;
    for (u32 x = 0u; x < dim; ++x) {
      const f32 u = (static_cast<f32>(x) + 0.5f) * inv_dim;

      const f32 edge_d = std::min(std::min(u, 1.0f - u), std::min(v, 1.0f - v));
      const f32 outer_groove = detail::Smoothstep(0.010f, 0.032f, edge_d);
      const f32 inner_recess = detail::Smoothstep(0.145f, 0.185f, edge_d);
      const f32 frame_height = outer_groove * (1.0f - 0.32f * inner_recess);

      const f32 rib = 0.5f + 0.5f * std::sin(v * 6.2831853f * 6.0f);
      const f32 rib_contrib = inner_recess * 0.04f * detail::Smoothstep(0.35f, 0.85f, rib);

      f32 bolt_height = 0.0f;
      f32 bolt_mask = 0.0f;
      for (const auto &center : kBoltCenters) {
        const f32 du = u - center[0];
        const f32 dv = v - center[1];
        const f32 dist = std::sqrt(du * du + dv * dv);
        const f32 head = 1.0f - detail::Smoothstep(0.022f, 0.034f, dist);
        const f32 slot = (std::abs(du) < 0.004f && dist < 0.020f) ? 0.45f : 0.0f;
        bolt_height = std::max(bolt_height, head * (0.28f - slot * 0.25f));
        bolt_mask = std::max(bolt_mask, head);
      }

      const f32 wear = detail::TileableFbm(u, v, 6u, 509u);
      const f32 micro = detail::TileableValueNoise(u, v, 32u, 613u);
      const f32 edge_wear = detail::Smoothstep(0.12f, 0.155f, edge_d) *
                            (1.0f - detail::Smoothstep(0.155f, 0.195f, edge_d));

      const f32 h = frame_height * 0.72f + rib_contrib + bolt_height + wear * 0.05f + micro * 0.02f;
      const size_t p_idx = static_cast<size_t>(y) * static_cast<size_t>(dim) + x;
      height[p_idx] = h;

      const f32 paint_val = (0.36f + 0.10f * wear + 0.03f * micro) *
                            (0.62f + 0.38f * outer_groove) * (1.0f - 0.10f * inner_recess);
      const f32 worn_metal = std::clamp(edge_wear * 0.55f + bolt_mask * 0.85f, 0.0f, 1.0f);

      const f32 r = std::clamp(paint_val * 0.94f + worn_metal * 0.28f, 0.0f, 1.0f);
      const f32 g = std::clamp(paint_val * 0.98f + worn_metal * 0.29f, 0.0f, 1.0f);
      const f32 b = std::clamp(paint_val * 1.04f + worn_metal * 0.31f, 0.0f, 1.0f);

      const f32 groove_ao = 0.42f + 0.58f * outer_groove;
      const f32 recess_ao = 1.0f - 0.18f * edge_wear;
      const f32 ao = std::clamp(groove_ao * recess_ao, 0.0f, 1.0f);
      const f32 rough = std::clamp(0.56f + 0.16f * (1.0f - wear) - 0.24f * worn_metal +
                                       0.20f * (1.0f - outer_groove),
                                   0.18f, 0.95f);
      const f32 metal = std::clamp(0.18f + 0.72f * worn_metal, 0.0f, 1.0f);

      const size_t idx = p_idx * 4u;
      maps.albedo_rgba8[idx + 0u] = detail::FloatToUnorm8(r);
      maps.albedo_rgba8[idx + 1u] = detail::FloatToUnorm8(g);
      maps.albedo_rgba8[idx + 2u] = detail::FloatToUnorm8(b);
      maps.albedo_rgba8[idx + 3u] = 255u;

      maps.orm_rgba8[idx + 0u] = detail::FloatToUnorm8(ao);
      maps.orm_rgba8[idx + 1u] = detail::FloatToUnorm8(rough);
      maps.orm_rgba8[idx + 2u] = detail::FloatToUnorm8(metal);
      maps.orm_rgba8[idx + 3u] = 255u;
    }
  }

  detail::BuildNormalMapFromHeight(height, dim, 2.6f, maps.normal_rgba8);
  return maps;
}

[[nodiscard]] inline ProceduralPbrMaps GenerateBrushedMetalPbrMaps(u32 size = 256u) {
  const u32 dim = std::max(size, 4u);
  const size_t pixel_count = static_cast<size_t>(dim) * static_cast<size_t>(dim);

  ProceduralPbrMaps maps{};
  maps.width = dim;
  maps.height = dim;
  maps.albedo_rgba8.resize(pixel_count * 4u);
  maps.orm_rgba8.resize(pixel_count * 4u);

  std::vector<f32> height(pixel_count, 0.0f);
  const f32 inv_dim = 1.0f / static_cast<f32>(dim);

  for (u32 y = 0u; y < dim; ++y) {
    const f32 v = (static_cast<f32>(y) + 0.5f) * inv_dim;
    for (u32 x = 0u; x < dim; ++x) {
      const f32 u = (static_cast<f32>(x) + 0.5f) * inv_dim;

      const f32 streak_coarse = detail::TileableValueNoise(u, v * 8.0f, 4u, 719u) * 0.55f +
                                detail::TileableValueNoise(u, v * 16.0f, 8u, 823u) * 0.45f;
      const f32 streak_fine = detail::TileableValueNoise(u, v * 32.0f, 8u, 937u) * 0.60f +
                              detail::TileableValueNoise(u, v * 64.0f, 16u, 1031u) * 0.40f;
      const f32 macro_var = detail::TileableFbm(u, v, 4u, 1151u);

      const f32 brush = 0.55f * streak_coarse + 0.45f * streak_fine;
      const f32 h = 0.50f + 0.34f * brush + 0.16f * macro_var;

      const size_t p_idx = static_cast<size_t>(y) * static_cast<size_t>(dim) + x;
      height[p_idx] = h;

      const f32 base = 0.64f + 0.14f * brush + 0.06f * (macro_var - 0.5f);
      const f32 r = std::clamp(base * 0.98f, 0.0f, 1.0f);
      const f32 g = std::clamp(base * 1.00f, 0.0f, 1.0f);
      const f32 b = std::clamp(base * 1.03f, 0.0f, 1.0f);

      const f32 ao = std::clamp(0.88f + 0.12f * brush, 0.0f, 1.0f);
      const f32 rough =
          std::clamp(0.22f + 0.18f * (1.0f - brush) + 0.08f * (macro_var - 0.5f), 0.10f, 0.55f);
      const f32 metal = 0.94f;

      const size_t idx = p_idx * 4u;
      maps.albedo_rgba8[idx + 0u] = detail::FloatToUnorm8(r);
      maps.albedo_rgba8[idx + 1u] = detail::FloatToUnorm8(g);
      maps.albedo_rgba8[idx + 2u] = detail::FloatToUnorm8(b);
      maps.albedo_rgba8[idx + 3u] = 255u;

      maps.orm_rgba8[idx + 0u] = detail::FloatToUnorm8(ao);
      maps.orm_rgba8[idx + 1u] = detail::FloatToUnorm8(rough);
      maps.orm_rgba8[idx + 2u] = detail::FloatToUnorm8(metal);
      maps.orm_rgba8[idx + 3u] = 255u;
    }
  }

  detail::BuildNormalMapFromHeight(height, dim, 1.4f, maps.normal_rgba8);
  return maps;
}

} /* namespace mosaic::sample_assets */
