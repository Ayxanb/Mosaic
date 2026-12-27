#pragma once

// Reverse-Z with [0,1] depth range (GLM_FORCE_DEPTH_ZERO_TO_ONE).
// Near = 1.0, far = 0.0, clear = 0.0. All projections must go through
// ReverseZPerspective() or ReverseZOrtho() below - never hand-roll.

#include <mosaic/base/defines.hpp>
#include <mosaic/rhi/types.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace mosaic::gfx_3d {

/// Clear value for depth: the far plane.
inline constexpr f32 kDepthClearFar = 0.0f;

/// "At least as close as stored", the standard depth test.
inline constexpr rhi::ComparisonFunc kDepthCompareEqualOk = rhi::ComparisonFunc::GREATER_EQUAL;

/// "Strictly closer than stored".
inline constexpr rhi::ComparisonFunc kDepthCompareStrict = rhi::ComparisonFunc::GREATER;

/// NDC depths for unprojecting screen pixels to world rays. Reverse-Z swaps them; getting them
/// backwards silently inverts the ray.
inline constexpr f32 kNdcDepthNear = 1.0f;
inline constexpr f32 kNdcDepthFar = 0.0f;

// rhi/types.hpp declares its defaults before this header exists, so this
// assertion guarantees the default matches the convention below.
static_assert(rhi::DepthStencilState{}.depth_func == kDepthCompareEqualOk,
              "DepthStencilState default drifted from convention.");

/// Right-handed perspective with near -> 1 and far -> 0; fovy is the vertical field of view in
/// radians and aspect is width / height.
MOSAIC_INLINE glm::mat4 ReverseZPerspective(f32 fovy_radians, f32 aspect, f32 near_plane,
                                            f32 far_plane) {
  glm::mat4 p = glm::perspective(fovy_radians, aspect, near_plane, far_plane);
  p[2][2] = near_plane / (far_plane - near_plane);
  p[3][2] = (far_plane * near_plane) / (far_plane - near_plane);
  return p;
}

/// Right-handed orthographic projection with near -> 1 and far -> 0.
MOSAIC_INLINE glm::mat4 ReverseZOrtho(f32 left, f32 right, f32 bottom, f32 top, f32 near_plane,
                                      f32 far_plane) {
  glm::mat4 p = glm::ortho(left, right, bottom, top, near_plane, far_plane);
  p[2][2] = 1.0f / (far_plane - near_plane);
  p[3][2] = far_plane / (far_plane - near_plane);
  return p;
}

/// World-space ray returned by ScreenPointToRay.
struct Ray {
  glm::vec3 origin{0.0f};
  glm::vec3 direction{0.0f, 0.0f, -1.0f};
};

/// Unprojects a pixel (top-left origin) into a ray that starts on the near plane, with unit
/// direction. Returns a default Ray for an empty viewport or a degenerate matrix.
MOSAIC_INLINE Ray ScreenPointToRay(f32 screen_x, f32 screen_y, f32 viewport_w, f32 viewport_h,
                                   const glm::mat4 &inv_view_proj) {
  if (viewport_w <= 0.0f || viewport_h <= 0.0f) {
    return Ray{};
  }
  const f32 ndc_x = (2.0f * screen_x) / viewport_w - 1.0f;
  const f32 ndc_y = 1.0f - (2.0f * screen_y) / viewport_h;

  const glm::vec4 near_clip = inv_view_proj * glm::vec4(ndc_x, ndc_y, kNdcDepthNear, 1.0f);
  const glm::vec4 far_clip = inv_view_proj * glm::vec4(ndc_x, ndc_y, kNdcDepthFar, 1.0f);
  if (glm::abs(near_clip.w) <= 1e-8f || glm::abs(far_clip.w) <= 1e-8f) {
    return Ray{};
  }

  const glm::vec3 near_world = glm::vec3(near_clip) / near_clip.w;
  const glm::vec3 far_world = glm::vec3(far_clip) / far_clip.w;
  const glm::vec3 delta = far_world - near_world;
  if (glm::dot(delta, delta) <= 0.0f) {
    return Ray{near_world, glm::vec3{0.0f, 0.0f, -1.0f}};
  }
  return Ray{near_world, glm::normalize(delta)};
}

/// Radical inverse of index in the given base, in [0, 1).
[[nodiscard]] MOSAIC_INLINE f32 HaltonSequence(u32 index, u32 base) noexcept {
  f32 result = 0.0f;
  const f32 inv_base = 1.0f / static_cast<f32>(base);
  f32 f = inv_base;
  u32 i = index;
  while (i > 0u) {
    result += f * static_cast<f32>(i % base);
    i /= base;
    f *= inv_base;
  }
  return result;
}

/// Halton (2, 3) sub-pixel jitter in NDC units for a frame index, at most half a pixel on each
/// axis; the sequence repeats every sample_count frames.
[[nodiscard]] MOSAIC_INLINE glm::vec2 ComputeTaaJitterNdc(u32 frame_index, u32 width, u32 height,
                                                          u32 sample_count = 16u) noexcept {
  const u32 count = (sample_count > 0u) ? sample_count : 1u;
  const u32 sample_idx = (frame_index % count) + 1u;
  const f32 offset_x = HaltonSequence(sample_idx, 2u) - 0.5f;
  const f32 offset_y = HaltonSequence(sample_idx, 3u) - 0.5f;
  const f32 w = static_cast<f32>((width > 0u) ? width : 1u);
  const f32 h = static_cast<f32>((height > 0u) ? height : 1u);
  return glm::vec2{(2.0f * offset_x) / w, (2.0f * offset_y) / h};
}

/// Shifts the image of a perspective or orthographic projection by jitter_ndc at every depth.
[[nodiscard]] MOSAIC_INLINE glm::mat4 ApplyTaaJitter(const glm::mat4 &proj,
                                                     const glm::vec2 &jitter_ndc) noexcept {
  glm::mat4 jittered = proj;
  for (i32 c = 0; c < 4; ++c) { // clip.xy += jitter * clip.w
    jittered[c][0] += jitter_ndc.x * proj[c][3];
    jittered[c][1] += jitter_ndc.y * proj[c][3];
  }
  return jittered;
}

} // namespace mosaic::gfx_3d
