#include <doctest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

#include <mosaic/gfx/pass.hpp>
#include <mosaic/gfx_3d/clustered_lighting.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::gfx_3d;

/* Projects a view-space point through ReverseZPerspective and Vulkan's
 * negative-height viewport into screen-space pixel coordinates (top-left
 * origin) and linear positive depth d = -view_pos.z. */
struct ProjectedSample {
  glm::vec2 pixel{0.0f};
  glm::vec3 ndc{0.0f};
  f32 linear_depth = 0.0f;
  u32 cx = 0u;
  u32 cy = 0u;
  u32 cz = 0u;
};

ProjectedSample ProjectViewPointToCluster(const glm::vec3 &view_pos, const glm::mat4 &proj,
                                          f32 z_near, f32 z_far, f32 viewport_w, f32 viewport_h) {
  const glm::vec4 clip = proj * glm::vec4{view_pos, 1.0f};
  const glm::vec3 ndc = glm::vec3{clip} / clip.w;

  /* Vulkan negative-height viewport: ndc_x in [-1, 1] -> [0, W],
   * ndc_y in [+1, -1] -> [0, H] (top-left origin). */
  const f32 px = (ndc.x * 0.5f + 0.5f) * viewport_w;
  const f32 py = (0.5f - ndc.y * 0.5f) * viewport_h;
  const f32 d = -view_pos.z;

  const f32 norm_x = std::clamp(px / viewport_w, 0.0f, 0.999999f);
  const f32 norm_y = std::clamp(py / viewport_h, 0.0f, 0.999999f);
  const u32 cx = std::min(static_cast<u32>(std::floor(norm_x * static_cast<f32>(kClusterDimX))),
                          kClusterDimX - 1u);
  const u32 cy = std::min(static_cast<u32>(std::floor(norm_y * static_cast<f32>(kClusterDimY))),
                          kClusterDimY - 1u);
  const u32 cz = ComputeClusterDepthSlice(d, z_near, z_far, kClusterDimZ);

  return ProjectedSample{
      .pixel = glm::vec2{px, py},
      .ndc = ndc,
      .linear_depth = d,
      .cx = cx,
      .cy = cy,
      .cz = cz,
  };
}

} /* namespace */

TEST_SUITE("ClusteredLighting") {

  TEST_CASE("Clustered lighting and FrameUniforms structs match GPU shader ABI "
            "sizes and offsets") {
    CHECK(kClusterDimX == 16u);
    CHECK(kClusterDimY == 9u);
    CHECK(kClusterDimZ == 24u);
    CHECK(kClusterCount == 3456u);
    CHECK(kMaxLightsPerCluster == 64u);
    CHECK(kMaxClusteredLights == 1024u);
    CHECK(kLightBatchSize == 64u);

    CHECK(sizeof(GpuLight) == 64u);
    CHECK(offsetof(GpuLight, pos_range) == 0u);
    CHECK(offsetof(GpuLight, color_intensity) == 16u);
    CHECK(offsetof(GpuLight, dir_cos_outer) == 32u);
    CHECK(offsetof(GpuLight, params) == 48u);

    CHECK(sizeof(ClusterAabb) == 32u);
    CHECK(offsetof(ClusterAabb, min_pt) == 0u);
    CHECK(offsetof(ClusterAabb, max_pt) == 16u);

    CHECK(sizeof(ClusterGridEntry) == 8u);
    CHECK(offsetof(ClusterGridEntry, offset) == 0u);
    CHECK(offsetof(ClusterGridEntry, count) == 4u);

    CHECK(sizeof(ClusterCullParams) == 160u);
    CHECK(offsetof(ClusterCullParams, inv_proj) == 0u);
    CHECK(offsetof(ClusterCullParams, view) == 64u);
    CHECK(offsetof(ClusterCullParams, depth_viewport) == 128u);
    CHECK(offsetof(ClusterCullParams, dims_count) == 144u);

    CHECK(sizeof(ClusterCullPush) == 20u);
    CHECK(offsetof(ClusterCullPush, params_slot) == 0u);
    CHECK(offsetof(ClusterCullPush, lights_slot) == 4u);
    CHECK(offsetof(ClusterCullPush, grid_slot) == 8u);
    CHECK(offsetof(ClusterCullPush, light_indices_slot) == 12u);
    CHECK(offsetof(ClusterCullPush, aabb_slot) == 16u);

    CHECK(sizeof(FrameUniforms) == 736u);
    CHECK(offsetof(FrameUniforms, view_proj) == 0u);
    CHECK(offsetof(FrameUniforms, inv_view_proj) == 64u);
    CHECK(offsetof(FrameUniforms, light_vp) == 128u);
    CHECK(offsetof(FrameUniforms, cascade_vp) == 192u);
    CHECK(offsetof(FrameUniforms, cascade_splits) == 448u);
    CHECK(offsetof(FrameUniforms, cam_pos) == 464u);
    CHECK(offsetof(FrameUniforms, sun_dir) == 480u);
    CHECK(offsetof(FrameUniforms, sun_color) == 496u);
    CHECK(offsetof(FrameUniforms, sky_zenith) == 512u);
    CHECK(offsetof(FrameUniforms, sky_horizon) == 528u);
    CHECK(offsetof(FrameUniforms, ground_col) == 544u);
    CHECK(offsetof(FrameUniforms, slots) == 560u);
    CHECK(offsetof(FrameUniforms, view) == 576u);
    CHECK(offsetof(FrameUniforms, cluster_params) == 640u);
    CHECK(offsetof(FrameUniforms, cluster_slots) == 656u);
    CHECK(offsetof(FrameUniforms, ibl_slots) == 672u);

    CHECK(sizeof(ForwardDrawPush) == 128u);
  }

  TEST_CASE("GpuLight Point and Spot factories normalize direction, clamp "
            "angles, and pack cos_inner") {
    const GpuLight pt = GpuLight::Point({1.0f, 2.0f, 3.0f}, 12.0f, {0.8f, 0.5f, 0.2f}, 4.0f);
    CHECK(pt.pos_range.x == doctest::Approx(1.0f));
    CHECK(pt.pos_range.y == doctest::Approx(2.0f));
    CHECK(pt.pos_range.z == doctest::Approx(3.0f));
    CHECK(pt.pos_range.w == doctest::Approx(12.0f));
    CHECK(pt.color_intensity.a == doctest::Approx(4.0f));
    CHECK(pt.params.x == kLightTypePoint);
    CHECK((pt.params.z & kLightFlagEnabled) != 0u);

    /* Negative range/intensity clamp cleanly to 0. */
    const GpuLight pt_neg = GpuLight::Point({0.0f, 0.0f, 0.0f}, -5.0f, {1.0f, 1.0f, 1.0f}, -2.0f);
    CHECK(pt_neg.pos_range.w == 0.0f);
    CHECK(pt_neg.color_intensity.a == 0.0f);

    /* Spot light normalizes direction and ensures cos_inner >= cos_outer. */
    const GpuLight sp =
        GpuLight::Spot({0.0f, 5.0f, 0.0f}, {0.0f, -3.0f, -4.0f}, 20.0f, {1.0f, 0.9f, 0.8f}, 3.0f,
                       glm::radians(40.0f), glm::radians(25.0f));
    CHECK(sp.params.x == kLightTypeSpot);
    CHECK((sp.params.z & kLightFlagEnabled) != 0u);
    CHECK(glm::length(glm::vec3{sp.dir_cos_outer}) == doctest::Approx(1.0f).epsilon(1e-5f));
    const f32 cos_outer = sp.dir_cos_outer.w;
    const f32 cos_inner = std::bit_cast<f32>(sp.params.y);
    CHECK(cos_outer == doctest::Approx(std::cos(glm::radians(25.0f))).epsilon(1e-5f));
    CHECK(cos_inner >= cos_outer);

    /* Degenerate zero direction falls back to -Y unit vector. */
    const GpuLight sp_zero =
        GpuLight::Spot({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 10.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(15.0f), glm::radians(30.0f));
    CHECK(sp_zero.dir_cos_outer.x == doctest::Approx(0.0f));
    CHECK(sp_zero.dir_cos_outer.y == doctest::Approx(-1.0f));
    CHECK(sp_zero.dir_cos_outer.z == doctest::Approx(0.0f));
  }

  TEST_CASE("Logarithmic depth slicing is monotonic, continuous at boundaries, "
            "and clamps out-of-range depths") {
    const f32 z_near = 0.1f;
    const f32 z_far = 200.0f;

    /* Near, far, and out-of-range clamping. */
    CHECK(ComputeClusterDepthSlice(z_near, z_near, z_far) == 0u);
    CHECK(ComputeClusterDepthSlice(z_near * 0.5f, z_near, z_far) == 0u);
    CHECK(ComputeClusterDepthSlice(-10.0f, z_near, z_far) == 0u);
    CHECK(ComputeClusterDepthSlice(z_far, z_near, z_far) == kClusterDimZ - 1u);
    CHECK(ComputeClusterDepthSlice(z_far * 2.0f, z_near, z_far) == kClusterDimZ - 1u);

    /* Degenerate z_near <= 0 and dim_z == 0 must not produce NaN or OOB. */
    CHECK(ComputeClusterDepthSlice(5.0f, 0.0f, 100.0f) < kClusterDimZ);
    CHECK(ComputeClusterDepthSlice(5.0f, -1.0f, -0.5f) < kClusterDimZ);
    CHECK(ComputeClusterDepthSlice(5.0f, z_near, z_far, 0u) == 0u);

    /* Exact continuity: d_far(k) == d_near(k + 1) across all 24 slices, and
     * geometric midpoint of each slice maps back to that exact slice. */
    f32 prev_far = z_near;
    for (u32 k = 0u; k < kClusterDimZ; ++k) {
      const auto [d_near, d_far] = ComputeClusterSliceDepthRange(k, z_near, z_far, kClusterDimZ);
      CHECK(d_near == doctest::Approx(prev_far).epsilon(1e-5f));
      CHECK(d_far > d_near);
      const f32 d_mid = std::sqrt(d_near * d_far);
      CHECK(ComputeClusterDepthSlice(d_mid, z_near, z_far, kClusterDimZ) == k);

      /* Boundary point d_near(k) must land in slice k or k-1 (shared plane),
       * and lie on the exact plane of the resulting slice. */
      const u32 boundary_slice = ComputeClusterDepthSlice(d_near, z_near, z_far, kClusterDimZ);
      CHECK((boundary_slice == k || (k > 0u && boundary_slice == k - 1u)));
      const auto [b_near, b_far] =
          ComputeClusterSliceDepthRange(boundary_slice, z_near, z_far, kClusterDimZ);
      CHECK(d_near >= b_near - 1e-4f);
      CHECK(d_near <= b_far + 1e-4f);

      prev_far = d_far;
    }
    CHECK(prev_far == doctest::Approx(z_far).epsilon(1e-3f));

    /* Monotonicity over 1000 logarithmic samples. */
    u32 prev_slice = 0u;
    for (u32 i = 0u; i <= 1000u; ++i) {
      const f32 t = static_cast<f32>(i) / 1000.0f;
      const f32 d = z_near * std::pow(z_far / z_near, t);
      const u32 s = ComputeClusterDepthSlice(d, z_near, z_far, kClusterDimZ);
      CHECK(s >= prev_slice);
      CHECK(s < kClusterDimZ);
      prev_slice = s;
    }
  }

  TEST_CASE("3D projection-to-cluster round-trip verifies Vulkan Y-flip and "
            "exact containment across all 16x9x24 boundaries") {
    const f32 z_near = 0.1f;
    const f32 z_far = 200.0f;
    const f32 vp_w = 1920.0f;
    const f32 vp_h = 1080.0f;
    const f32 aspect = vp_w / vp_h;
    const glm::mat4 proj = ReverseZPerspective(glm::radians(60.0f), aspect, z_near, z_far);
    const glm::mat4 inv_proj = glm::inverse(proj);

    /* Explicit Vulkan negative-height viewport Y-flip check:
     * Upper-left quadrant (view x < 0, view y > 0) -> ndc_x < 0, ndc_y > 0
     * -> screen pixel.x < W/2, pixel.y < H/2 -> cx < 8, cy < 4. */
    {
      const glm::vec3 upper_left_view{-2.0f, 1.5f, -10.0f};
      const ProjectedSample s =
          ProjectViewPointToCluster(upper_left_view, proj, z_near, z_far, vp_w, vp_h);
      CHECK(s.ndc.x < 0.0f);
      CHECK(s.ndc.y > 0.0f);
      CHECK(s.pixel.x < vp_w * 0.5f);
      CHECK(s.pixel.y < vp_h * 0.5f);
      CHECK(s.cx < kClusterDimX / 2u);
      CHECK(s.cy < kClusterDimY / 2u);

      const auto [ul_min, ul_max] =
          ComputeClusterAabbViewSpace(0u, 0u, s.cz, inv_proj, z_near, z_far);
      CHECK(ul_max.x < 0.0f);
      CHECK(ul_min.y > 0.0f);

      const auto [aabb_min, aabb_max] =
          ComputeClusterAabbViewSpace(s.cx, s.cy, s.cz, inv_proj, z_near, z_far);
      CHECK(upper_left_view.x >= aabb_min.x - 1e-4f);
      CHECK(upper_left_view.x <= aabb_max.x + 1e-4f);
      CHECK(upper_left_view.y >= aabb_min.y - 1e-4f);
      CHECK(upper_left_view.y <= aabb_max.y + 1e-4f);
      CHECK(upper_left_view.z >= aabb_min.z - 1e-4f);
      CHECK(upper_left_view.z <= aabb_max.z + 1e-4f);
    }

    /* Lower-right quadrant (view x > 0, view y < 0) -> cx >= 8, cy >= 5. */
    {
      const glm::vec3 lower_right_view{2.0f, -1.5f, -10.0f};
      const ProjectedSample s =
          ProjectViewPointToCluster(lower_right_view, proj, z_near, z_far, vp_w, vp_h);
      CHECK(s.ndc.x > 0.0f);
      CHECK(s.ndc.y < 0.0f);
      CHECK(s.pixel.x > vp_w * 0.5f);
      CHECK(s.pixel.y > vp_h * 0.5f);
      CHECK(s.cx >= kClusterDimX / 2u);
      CHECK(s.cy > kClusterDimY / 2u);

      const auto [lr_min, lr_max] = ComputeClusterAabbViewSpace(
          kClusterDimX - 1u, kClusterDimY - 1u, s.cz, inv_proj, z_near, z_far);
      CHECK(lr_min.x > 0.0f);
      CHECK(lr_max.y < 0.0f);
    }

    /* Center row cy = 4 (odd dim_y = 9) must straddle view y = 0 symmetrically. */
    {
      const auto [mid_min, mid_max] =
          ComputeClusterAabbViewSpace(8u, 4u, 10u, inv_proj, z_near, z_far);
      CHECK(mid_min.y < 0.0f);
      CHECK(mid_max.y > 0.0f);
      CHECK(mid_min.y == doctest::Approx(-mid_max.y).epsilon(1e-4f));
    }

    /* Exhaustive round-trip across ALL 16x9x24 = 3456 clusters (cell centers)
     * plus 576+ corner/edge boundary samples. */
    const f32 tan_half_fov = std::tan(glm::radians(60.0f) * 0.5f);
    u32 tested_points = 0u;

    for (u32 cz = 0u; cz < kClusterDimZ; ++cz) {
      const auto [d_near, d_far] = ComputeClusterSliceDepthRange(cz, z_near, z_far, kClusterDimZ);
      const f32 d_mid = std::sqrt(d_near * d_far);

      for (u32 cy = 0u; cy < kClusterDimY; ++cy) {
        const f32 ndc_y_mid =
            1.0f - 2.0f * ((static_cast<f32>(cy) + 0.5f) / static_cast<f32>(kClusterDimY));

        for (u32 cx = 0u; cx < kClusterDimX; ++cx) {
          const f32 ndc_x_mid =
              2.0f * ((static_cast<f32>(cx) + 0.5f) / static_cast<f32>(kClusterDimX)) - 1.0f;

          const glm::vec3 view_pt{
              ndc_x_mid * d_mid * tan_half_fov * aspect,
              ndc_y_mid * d_mid * tan_half_fov,
              -d_mid,
          };

          const ProjectedSample s =
              ProjectViewPointToCluster(view_pt, proj, z_near, z_far, vp_w, vp_h);
          REQUIRE(s.cx == cx);
          REQUIRE(s.cy == cy);
          REQUIRE(s.cz == cz);

          const auto [aabb_min, aabb_max] =
              ComputeClusterAabbViewSpace(s.cx, s.cy, s.cz, inv_proj, z_near, z_far);
          const f32 eps = 1e-4f * std::max(1.0f, d_far);
          REQUIRE(view_pt.x >= aabb_min.x - eps);
          REQUIRE(view_pt.x <= aabb_max.x + eps);
          REQUIRE(view_pt.y >= aabb_min.y - eps);
          REQUIRE(view_pt.y <= aabb_max.y + eps);
          REQUIRE(view_pt.z >= aabb_min.z - eps);
          REQUIRE(view_pt.z <= aabb_max.z + eps);
          ++tested_points;
        }
      }
    }
    CHECK(tested_points == kClusterCount);

    /* Boundary corners and edges: inset by 1e-4 in NDC/depth from every
     * cluster corner on slices 0, 5, 11, 17, 23 and verify strict containment. */
    const std::array<u32, 5> sample_slices{0u, 5u, 11u, 17u, 23u};
    const std::array<f32, 2> corner_u{0.001f, 0.999f};
    for (u32 cz : sample_slices) {
      const auto [d_near, d_far] = ComputeClusterSliceDepthRange(cz, z_near, z_far, kClusterDimZ);
      for (f32 tz : corner_u) {
        const f32 d = d_near * std::pow(d_far / d_near, tz);
        for (u32 cy : {0u, 4u, 8u}) {
          for (f32 ty : corner_u) {
            const f32 ndc_y =
                1.0f - 2.0f * ((static_cast<f32>(cy) + ty) / static_cast<f32>(kClusterDimY));
            for (u32 cx : {0u, 7u, 8u, 15u}) {
              for (f32 tx : corner_u) {
                const f32 ndc_x =
                    2.0f * ((static_cast<f32>(cx) + tx) / static_cast<f32>(kClusterDimX)) - 1.0f;
                const glm::vec3 view_pt{
                    ndc_x * d * tan_half_fov * aspect,
                    ndc_y * d * tan_half_fov,
                    -d,
                };
                const ProjectedSample s =
                    ProjectViewPointToCluster(view_pt, proj, z_near, z_far, vp_w, vp_h);
                const auto [aabb_min, aabb_max] =
                    ComputeClusterAabbViewSpace(s.cx, s.cy, s.cz, inv_proj, z_near, z_far);
                const f32 eps = 1e-3f * std::max(1.0f, d_far);
                REQUIRE(view_pt.x >= aabb_min.x - eps);
                REQUIRE(view_pt.x <= aabb_max.x + eps);
                REQUIRE(view_pt.y >= aabb_min.y - eps);
                REQUIRE(view_pt.y <= aabb_max.y + eps);
                REQUIRE(view_pt.z >= aabb_min.z - eps);
                REQUIRE(view_pt.z <= aabb_max.z + eps);
              }
            }
          }
        }
      }
    }
  }

  TEST_CASE("Precomputed batch cluster AABBs match per-cluster reference "
            "across all 3,456 clusters") {
    const f32 z_near = 0.1f;
    const f32 z_far = 200.0f;
    const glm::mat4 proj = ReverseZPerspective(glm::radians(60.0f), 16.0f / 9.0f, z_near, z_far);
    const glm::mat4 inv_proj = glm::inverse(proj);

    std::vector<ClusterAabb> batch_aabbs(kClusterCount);
    ComputeClusterAabbsViewSpace(
        inv_proj, z_near, z_far,
        std::span<ClusterAabb, kClusterCount>{batch_aabbs.data(), kClusterCount});

    constexpr u32 kSliceArea = kClusterDimX * kClusterDimY;
    for (u32 cz = 0u; cz < kClusterDimZ; ++cz) {
      for (u32 cy = 0u; cy < kClusterDimY; ++cy) {
        for (u32 cx = 0u; cx < kClusterDimX; ++cx) {
          const u32 idx = cx + cy * kClusterDimX + cz * kSliceArea;
          const auto [ref_min, ref_max] =
              ComputeClusterAabbViewSpace(cx, cy, cz, inv_proj, z_near, z_far);
          const ClusterAabb &got = batch_aabbs[idx];
          REQUIRE(got.min_pt.x == doctest::Approx(ref_min.x).epsilon(1e-6f));
          REQUIRE(got.min_pt.y == doctest::Approx(ref_min.y).epsilon(1e-6f));
          REQUIRE(got.min_pt.z == doctest::Approx(ref_min.z).epsilon(1e-6f));
          REQUIRE(got.max_pt.x == doctest::Approx(ref_max.x).epsilon(1e-6f));
          REQUIRE(got.max_pt.y == doctest::Approx(ref_max.y).epsilon(1e-6f));
          REQUIRE(got.max_pt.z == doctest::Approx(ref_max.z).epsilon(1e-6f));
        }
      }
    }
  }

  TEST_CASE("TransformLightToViewSpace transforms point positions and spot "
            "directions once on CPU without altering world-space light data") {
    const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 0.0f, 10.0f}, glm::vec3{0.0f, 0.0f, 0.0f},
                                       glm::vec3{0.0f, 1.0f, 0.0f});

    const GpuLight pt_world = GpuLight::Point({3.0f, -2.0f, 4.0f}, 15.0f, {0.5f, 0.6f, 0.7f}, 2.5f);
    const GpuLight pt_view = TransformLightToViewSpace(pt_world, view);
    CHECK(pt_view.pos_range.x == doctest::Approx(3.0f).epsilon(1e-5f));
    CHECK(pt_view.pos_range.y == doctest::Approx(-2.0f).epsilon(1e-5f));
    CHECK(pt_view.pos_range.z == doctest::Approx(-6.0f).epsilon(1e-5f));
    CHECK(pt_view.pos_range.w == doctest::Approx(15.0f));
    CHECK(pt_view.color_intensity.a == doctest::Approx(2.5f));
    CHECK(pt_view.params == pt_world.params);

    /* 90-degree yaw rotation around +Y maps world +X to view -Z. */
    const glm::mat4 rot_view =
        glm::rotate(glm::mat4{1.0f}, glm::radians(90.0f), glm::vec3{0.0f, 1.0f, 0.0f});
    const GpuLight sp_world =
        GpuLight::Spot({1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 20.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(15.0f), glm::radians(30.0f));
    const GpuLight sp_view = TransformLightToViewSpace(sp_world, rot_view);
    CHECK(sp_view.pos_range.x == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(sp_view.pos_range.z == doctest::Approx(-1.0f).epsilon(1e-5f));
    CHECK(sp_view.dir_cos_outer.x == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(sp_view.dir_cos_outer.y == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(sp_view.dir_cos_outer.z == doctest::Approx(-1.0f).epsilon(1e-5f));
    CHECK(sp_view.dir_cos_outer.w == doctest::Approx(sp_world.dir_cos_outer.w));
  }

  TEST_CASE("Point light sphere-vs-AABB culling handles inside, tangent, "
            "outside, behind camera, zero-range, and disabled lights") {
    const glm::mat4 identity_view{1.0f};
    const glm::vec3 aabb_min{-2.0f, -2.0f, -12.0f};
    const glm::vec3 aabb_max{2.0f, 2.0f, -8.0f};

    /* Strictly inside AABB. */
    const GpuLight inside = GpuLight::Point({0.0f, 0.0f, -10.0f}, 1.0f, {1.0f, 1.0f, 1.0f});
    CHECK(TestLightAgainstClusterAabb(inside, identity_view, aabb_min, aabb_max));

    /* Exactly tangent to +X face (x = 5.0, range = 3.0 touches x = 2.0). */
    const GpuLight tangent = GpuLight::Point({5.0f, 0.0f, -10.0f}, 3.0f, {1.0f, 1.0f, 1.0f});
    CHECK(TestLightAgainstClusterAabb(tangent, identity_view, aabb_min, aabb_max));

    /* Just outside +X face (x = 5.01, range = 3.0). */
    const GpuLight outside = GpuLight::Point({5.01f, 0.0f, -10.0f}, 3.0f, {1.0f, 1.0f, 1.0f});
    CHECK_FALSE(TestLightAgainstClusterAabb(outside, identity_view, aabb_min, aabb_max));

    /* Behind camera (z = +5.0, range = 10.0 does not reach z = -8.0). */
    const GpuLight behind = GpuLight::Point({0.0f, 0.0f, 5.0f}, 10.0f, {1.0f, 1.0f, 1.0f});
    CHECK_FALSE(TestLightAgainstClusterAabb(behind, identity_view, aabb_min, aabb_max));

    /* Behind camera but huge range reaches into cluster. */
    const GpuLight behind_reaches = GpuLight::Point({0.0f, 0.0f, 5.0f}, 15.0f, {1.0f, 1.0f, 1.0f});
    CHECK(TestLightAgainstClusterAabb(behind_reaches, identity_view, aabb_min, aabb_max));

    /* Zero range rejected. */
    const GpuLight zero_range = GpuLight::Point({0.0f, 0.0f, -10.0f}, 0.0f, {1.0f, 1.0f, 1.0f});
    CHECK_FALSE(TestLightAgainstClusterAabb(zero_range, identity_view, aabb_min, aabb_max));

    /* Disabled light rejected even when centered inside cluster. */
    GpuLight disabled = inside;
    disabled.params.z &= ~kLightFlagEnabled;
    CHECK_FALSE(TestLightAgainstClusterAabb(disabled, identity_view, aabb_min, aabb_max));

    /* Non-identity camera view transform transforms world position properly. */
    const glm::mat4 translated_view =
        glm::translate(glm::mat4{1.0f}, glm::vec3{-100.0f, 0.0f, 0.0f});
    const GpuLight world_light = GpuLight::Point({100.0f, 0.0f, -10.0f}, 1.0f, {1.0f, 1.0f, 1.0f});
    CHECK(TestLightAgainstClusterAabb(world_light, translated_view, aabb_min, aabb_max));
  }

  TEST_CASE("Spot light cone-vs-AABB culling handles all directions, wide and "
            "narrow cones, behind apex, and apex inside cluster") {
    const glm::mat4 view{1.0f};
    const glm::vec3 aabb_min{-1.0f, -1.0f, -11.0f};
    const glm::vec3 aabb_max{1.0f, 1.0f, -9.0f};

    /* 1. Pointing straight ahead (-Z) from origin into cluster at z = -10. */
    const GpuLight straight_ahead =
        GpuLight::Spot({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 20.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(15.0f), glm::radians(30.0f));
    CHECK(TestLightAgainstClusterAabb(straight_ahead, view, aabb_min, aabb_max));

    /* 2. Pointing straight back (+Z) away from cluster (behind apex). */
    const GpuLight straight_back =
        GpuLight::Spot({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 20.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(15.0f), glm::radians(30.0f));
    CHECK_FALSE(TestLightAgainstClusterAabb(straight_back, view, aabb_min, aabb_max));

    /* 3. Pointing sideways (+X) from origin: cluster at (0, 0, -10) is 90 deg
     * off-axis, outside a 30-degree cone. */
    const GpuLight sideways =
        GpuLight::Spot({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 20.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(15.0f), glm::radians(30.0f));
    CHECK_FALSE(TestLightAgainstClusterAabb(sideways, view, aabb_min, aabb_max));

    /* 4. Pointing diagonally toward cluster from (-6, 0, -4) along (+1, 0, -1). */
    const GpuLight diagonal_hit =
        GpuLight::Spot({-6.0f, 0.0f, -4.0f}, {1.0f, 0.0f, -1.0f}, 15.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(10.0f), glm::radians(20.0f));
    CHECK(TestLightAgainstClusterAabb(diagonal_hit, view, aabb_min, aabb_max));

    /* 5. Pointing diagonally away along (-1, 0, -1) from (-6, 0, -4). */
    const GpuLight diagonal_miss =
        GpuLight::Spot({-6.0f, 0.0f, -4.0f}, {-1.0f, 0.0f, -1.0f}, 15.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(10.0f), glm::radians(20.0f));
    CHECK_FALSE(TestLightAgainstClusterAabb(diagonal_miss, view, aabb_min, aabb_max));

    /* 6. Narrow 10-degree cone aimed at cluster center hits, aimed 35 deg off
     * misses. */
    const GpuLight narrow_hit =
        GpuLight::Spot({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 20.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(5.0f), glm::radians(10.0f));
    CHECK(TestLightAgainstClusterAabb(narrow_hit, view, aabb_min, aabb_max));

    const GpuLight narrow_miss = GpuLight::Spot(
        {0.0f, 0.0f, 0.0f}, {std::sin(glm::radians(35.0f)), 0.0f, -std::cos(glm::radians(35.0f))},
        20.0f, {1.0f, 1.0f, 1.0f}, 1.0f, glm::radians(5.0f), glm::radians(10.0f));
    CHECK_FALSE(TestLightAgainstClusterAabb(narrow_miss, view, aabb_min, aabb_max));

    /* 7. Wide cone (outer_deg = 120 > 90) falls back conservatively to sphere
     * test and accepts cluster even when aimed sideways. */
    const GpuLight wide_cone =
        GpuLight::Spot({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 20.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(90.0f), glm::radians(120.0f));
    CHECK(wide_cone.dir_cos_outer.w < 0.0f);
    CHECK(TestLightAgainstClusterAabb(wide_cone, view, aabb_min, aabb_max));

    /* 8. Apex strictly inside the cluster AABB is ALWAYS accepted regardless
     * of direction or narrow angle. */
    const GpuLight apex_inside =
        GpuLight::Spot({0.0f, 0.0f, -10.0f}, {0.0f, 1.0f, 0.0f}, 5.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(2.0f), glm::radians(5.0f));
    CHECK(TestLightAgainstClusterAabb(apex_inside, view, aabb_min, aabb_max));

    /* 9. Front cap cull: range too short to reach cluster along axis. */
    const GpuLight short_range =
        GpuLight::Spot({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 5.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(15.0f), glm::radians(30.0f));
    CHECK_FALSE(TestLightAgainstClusterAabb(short_range, view, aabb_min, aabb_max));

    /* 10. Equal inner == outer degrees (narrow 0.5 deg) must not produce NaN. */
    const GpuLight equal_angles =
        GpuLight::Spot({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 20.0f, {1.0f, 1.0f, 1.0f}, 1.0f,
                       glm::radians(0.5f), glm::radians(0.5f));
    CHECK(TestLightAgainstClusterAabb(equal_angles, view, aabb_min, aabb_max));
  }

  TEST_CASE("ClusteredLightingPass Null-RHI lifecycle, dirty-flag AABB cache, "
            "Dispatch with 0 and N lights, SetCustomPipeline, and Destroy") {
    auto dev_res = rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping ClusteredLightingPass RHI test (no headless device): ",
              dev_res.error().message);
      return;
#endif
    }

    auto &device = **dev_res;

    const mosaic::test::StubShaders shaders;

    /* Invalid shader paths are rejected cleanly. */
    CHECK_FALSE(ClusteredLightingPass::Create(device, shaders.Get(), {.shader_path = ""}));
    CHECK_FALSE(ClusteredLightingPass::Create(device, shaders.Get(),
                                              {.shader_path = "nonexistent_cluster.spv"}));

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    auto pass_res = ClusteredLightingPass::Create(device, shaders.Get());
    REQUIRE(pass_res.has_value());

    ClusteredLightingPass pass = std::move(*pass_res);
    CHECK(pass.IsValid());
    CHECK(pass.LightCount() == 0u);
    CHECK(pass.AabbRebuildCount() == 0u);
    CHECK(pass.LightsBufferSlot() != pass.ViewLightsBufferSlot());
    const rhi::PipelineHandle default_pipe = pass.Pipeline();
    CHECK(static_cast<bool>(default_pipe));

    /* Custom pipeline override and revert. */
    const rhi::PipelineHandle fake_custom = rhi::PipelineHandle::FromBits(0xCAFEBABEu);
    pass.SetCustomPipeline(fake_custom);
    CHECK(pass.Pipeline() == fake_custom);
    pass.SetCustomPipeline(rhi::PipelineHandle{});
    CHECK(pass.Pipeline() == default_pipe);

    const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 2.0f, 5.0f}, glm::vec3{0.0f, 0.0f, 0.0f},
                                       glm::vec3{0.0f, 1.0f, 0.0f});
    const glm::mat4 view_moved = glm::lookAt(
        glm::vec3{3.0f, 4.0f, 8.0f}, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    const glm::mat4 proj = ReverseZPerspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
    const glm::mat4 proj_wide =
        ReverseZPerspective(glm::radians(75.0f), 16.0f / 9.0f, 0.1f, 200.0f);

    gfx::RenderContext ctx;
    REQUIRE(ctx.Initialize(device, {.width = 1920u, .height = 1080u, .create_swapchain = false}));
    const auto run = [&](std::span<const GpuLight> frame_lights, const glm::mat4 &frame_view,
                         const glm::mat4 &frame_proj, f32 near_z, f32 far_z) {
      auto frame = ctx.BeginFrame(device);
      REQUIRE(frame.has_value());
      const auto grid = pass.AddToGraph(*frame, {.lights = frame_lights,
                                                 .view = frame_view,
                                                 .proj = frame_proj,
                                                 .near_z = near_z,
                                                 .far_z = far_z});
      CHECK(grid.IsValid());
      /* A pass whose output nothing reads is culled from the graph. */
      frame->AddPass("Consume")
          .ReadBuffer(grid, mosaic::rhi::PipelineStage::VertexShader)
          .SideEffect(true)
          .Execute([](mosaic::gfx::RenderPassCtx &) -> mosaic::VoidResult { return {}; });
      REQUIRE(ctx.EndFrame(device, *frame));
    };

    /* First dispatch builds and uploads cached cluster AABBs once. */
    run({}, view, proj, 0.1f, 200.0f);
    CHECK(pass.LightCount() == 0u);
    CHECK(pass.AabbRebuildCount() == 1u);

    /* Dispatch with N lights and moved camera view reuses cached AABBs. */
    const std::array<GpuLight, 3> lights{
        GpuLight::Point({0.0f, 2.0f, 0.0f}, 12.0f, {1.0f, 0.8f, 0.6f}, 4.0f),
        GpuLight::Spot({2.0f, 4.0f, 1.0f}, {-0.5f, -1.0f, -0.5f}, 18.0f, {0.6f, 0.8f, 1.0f}, 6.0f,
                       glm::radians(15.0f), glm::radians(30.0f)),
        GpuLight::Spot({-2.0f, 3.0f, -2.0f}, {0.0f, -1.0f, 0.0f}, 10.0f, {1.0f, 0.5f, 0.2f}, 2.0f,
                       glm::radians(0.5f), glm::radians(0.5f)),
    };
    run(lights, view_moved, proj, 0.1f, 200.0f);
    CHECK(pass.LightCount() == 3u);
    CHECK(pass.AabbRebuildCount() == 1u);

    /* Changing projection invalidates the AABB cache; the ring slot is reused only after the
     * frame that used it has completed. */
    for (u32 i = 0u; i < 2u * ClusteredLightingPass::kFramesInFlight; ++i) {
      run(lights, view_moved, proj_wide, 0.1f, 200.0f);
    }
    CHECK(pass.AabbRebuildCount() == 2u);

    /* Non-positive z_near is clamped safely and triggers a rebuild. */
    run(lights, view, proj_wide, 0.0f, 0.0f);
    CHECK(pass.LightCount() == 3u);
    CHECK(pass.AabbRebuildCount() == 3u);

    /* CPU frustum pre-cull keeps visible lights and drops behind/off-side/disabled lights. */
    GpuLight disabled_vis = GpuLight::Point({0.0f, 0.0f, -5.0f}, 5.0f, {1.0f, 1.0f, 1.0f}, 2.0f);
    disabled_vis.params.z &= ~kLightFlagEnabled;
    const std::array<GpuLight, 4> culled_set{
        GpuLight::Point({0.0f, 0.0f, -10.0f}, 4.0f, {1.0f, 1.0f, 1.0f}, 3.0f),
        GpuLight::Point({0.0f, 0.0f, 50.0f}, 5.0f, {1.0f, 1.0f, 1.0f}, 3.0f),
        GpuLight::Point({100.0f, 0.0f, -10.0f}, 4.0f, {1.0f, 1.0f, 1.0f}, 3.0f),
        disabled_vis,
    };
    run(culled_set, glm::mat4{1.0f}, proj_wide, 0.1f, 200.0f);
    CHECK(pass.LightCount() == 1u);

    ctx.Destroy(device);
    pass.Destroy();
    CHECK_FALSE(pass.IsValid());
    CHECK(pass.LightCount() == 0u);
    CHECK(pass.AabbRebuildCount() == 0u);
#endif
  }

} /* TEST_SUITE("ClusteredLighting") */
