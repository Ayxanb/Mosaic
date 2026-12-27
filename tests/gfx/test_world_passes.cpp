#include <doctest.h>

#include <array>
#include <bit>
#include <cmath>
#include <memory>

#include <glm/gtc/matrix_transform.hpp>

#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx_3d/decal_pass.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx_3d/outline_pass.hpp>
#include <mosaic/gfx_3d/particle_3d_pass.hpp>
#include <mosaic/gfx_3d/water_surface_pass.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

using namespace mosaic;
using namespace mosaic::gfx;
using namespace mosaic::gfx_3d;
using namespace mosaic::rhi;

namespace {

RenderCameraDesc MakeTestCamera() {
  RenderCameraDesc cam{};
  cam.position = {0.0f, 4.0f, 10.0f};
  cam.view = glm::lookAt(cam.position, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
  cam.fovy_rad = glm::radians(60.0f);
  cam.near_z = 0.1f;
  cam.far_z = 200.0f;
  cam.proj = ReverseZPerspective(cam.fovy_rad, 16.0f / 9.0f, cam.near_z, cam.far_z);
  return cam;
}

} // namespace

TEST_CASE("Phase3 world pass GPU struct layouts match shader ABIs") {
  CHECK(sizeof(WaterSurfacePush) == 128u);
  CHECK(sizeof(GpuDecalData) == 112u);
  CHECK(alignof(GpuDecalData) == 16u);
  CHECK(sizeof(GpuParticle3D) == 48u);
  CHECK(alignof(GpuParticle3D) == 16u);
}

TEST_CASE("WaterSurfacePass ComputePlanarReflectionViewProj reflects camera across y = h") {
  const RenderCameraDesc cam = MakeTestCamera();
  const f32 plane_h = 1.5f;
  const f32 bias = 0.05f;
  const PlanarReflectionCamera refl =
      ComputePlanarReflectionViewProj(cam.view, cam.proj, cam.position, plane_h, bias);

  // Camera at y=4.0 reflected across y=1.5 lands at y = 2*1.5 - 4.0 = -1.0.
  CHECK(refl.position.x == doctest::Approx(cam.position.x));
  CHECK(refl.position.y == doctest::Approx(-1.0f));
  CHECK(refl.position.z == doctest::Approx(cam.position.z));

  // Clip plane discards everything below y = plane_h - bias.
  CHECK(refl.clip_plane.x == doctest::Approx(0.0f));
  CHECK(refl.clip_plane.y == doctest::Approx(1.0f));
  CHECK(refl.clip_plane.z == doctest::Approx(0.0f));
  CHECK(refl.clip_plane.w == doctest::Approx(-plane_h + bias));

  // A point on the reflection plane y = plane_h maps identically in view space.
  const glm::vec4 on_plane{3.0f, plane_h, -2.0f, 1.0f};
  const glm::vec4 orig_v = cam.view * on_plane;
  const glm::vec4 refl_v = refl.view * on_plane;
  CHECK(refl_v.x == doctest::Approx(orig_v.x).epsilon(1e-4f));
  CHECK(refl_v.y == doctest::Approx(orig_v.y).epsilon(1e-4f));
  CHECK(refl_v.z == doctest::Approx(orig_v.z).epsilon(1e-4f));
}

TEST_CASE("Forward3DPipeline defaults keep Phase 3 passes off with zero allocations") {
  auto dev = RhiDevice::Create({});
  if (!dev) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    REQUIRE_MESSAGE(dev.has_value(), "Null RHI RhiDevice::Create failed: ", dev.error().message);
#else
    MESSAGE("Skipping: no RHI device: ", dev.error().message);
    return;
#endif
  }
  test::StubShaders shaders;

  const Forward3DConfig default_cfg{};
  CHECK_FALSE(default_cfg.enable_water);
  CHECK_FALSE(default_cfg.enable_decals);
  CHECK_FALSE(default_cfg.enable_outlines);
  CHECK_FALSE(default_cfg.enable_particles_3d);

  auto pipe = Forward3DPipeline::Create(**dev, shaders.Get(), default_cfg);
  REQUIRE(pipe.has_value());
  CHECK(pipe->Water() == nullptr);
  CHECK(pipe->Decals() == nullptr);
  CHECK(pipe->Outlines() == nullptr);
  CHECK(pipe->Particles3D() == nullptr);
}

TEST_CASE("Forward3DPipeline Phase 3 passes skip when empty and run when populated") {
  auto dev = RhiDevice::Create({});
  if (!dev) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    REQUIRE_MESSAGE(dev.has_value(), "Null RHI RhiDevice::Create failed: ", dev.error().message);
#else
    MESSAGE("Skipping: no RHI device: ", dev.error().message);
    return;
#endif
  }
  test::StubShaders shaders;

  RenderContext ctx;
  REQUIRE(ctx.Initialize(**dev, {.width = 320u,
                                 .height = 180u,
                                 .enable_gpu_profiler = false,
                                 .create_swapchain = false})
              .has_value());

  Forward3DConfig cfg{};
  cfg.enable_water = true;
  cfg.enable_decals = true;
  cfg.enable_outlines = true;
  cfg.enable_particles_3d = true;
  cfg.shadows = false;
  cfg.ssao = false;
  cfg.gpu_culling = false;
  cfg.clustered_lights = false;
  cfg.aa_mode = AntiAliasingMode::None;

  auto pipe = Forward3DPipeline::Create(**dev, shaders.Get(), cfg);
  REQUIRE(pipe.has_value());
  CHECK(pipe->Water() != nullptr);
  CHECK(pipe->Decals() != nullptr);
  CHECK(pipe->Outlines() != nullptr);
  CHECK(pipe->Particles3D() != nullptr);

  GpuScene scene;
  auto mesh_res = scene.UploadMesh(**dev, assets::MakeBoxMesh());
  REQUIRE(mesh_res.has_value());
  auto mat_res = scene.CreateMaterial({});
  REQUIRE(mat_res.has_value());
  scene.Submit({.model = glm::mat4(1.0f), .mesh = *mesh_res, .material = *mat_res});

  // Frame 1: all Phase 3 spans empty -> zero snapshot, zero reflection, zero counts.
  {
    auto frame = ctx.BeginFrame(**dev);
    REQUIRE(frame.has_value());
    const GraphHandle out = frame->Target("TestOut", Format::R8G8B8A8_UNORM, 320u, 180u);
    Forward3DFrameInput in{};
    in.scene = &scene;
    in.camera = MakeTestCamera();
    in.output = out;
    in.shadows = false;
    in.gpu_culling = false;
    in.clustered_lights = false;
    in.ssao = false;
    REQUIRE(pipe->AddToGraph(*frame, in).has_value());
    REQUIRE(ctx.EndFrame(**dev, *frame).has_value());

    const Forward3DStats &st = pipe->Stats();
    CHECK(st.water_surfaces == 0u);
    CHECK(st.decals == 0u);
    CHECK(st.outline_targets == 0u);
    CHECK(st.particles_3d == 0u);
    CHECK_FALSE(st.scene_snapshot_captured);
    CHECK_FALSE(st.planar_reflection_rendered);
  }

  // Frame 2: populate all four Phase 3 spans -> snapshot, reflection, and all four passes run.
  {
    std::array<WaterSurfaceInstance, 1> waters{};
    waters[0].plane_height = 0.0f;
    waters[0].reflection_enabled = true;

    std::array<GpuDecalData, 2> decals{};
    std::array<OutlineObject, 1> outlines{};
    outlines[0].mesh = *mesh_res;

    std::array<GpuParticle3D, 3> particles{};
    for (auto &p : particles) {
      p.meta.y = std::bit_cast<u32>(0.5f);
    }

    auto frame = ctx.BeginFrame(**dev);
    REQUIRE(frame.has_value());
    const GraphHandle out = frame->Target("TestOut", Format::R8G8B8A8_UNORM, 320u, 180u);
    Forward3DFrameInput in{};
    in.scene = &scene;
    in.camera = MakeTestCamera();
    in.output = out;
    in.shadows = false;
    in.gpu_culling = false;
    in.clustered_lights = false;
    in.ssao = false;
    in.water_surfaces = waters;
    in.decals = decals;
    in.outline_targets = outlines;
    in.particles_3d = particles;
    in.time_sec = 1.25f;
    REQUIRE(pipe->AddToGraph(*frame, in).has_value());
    REQUIRE(ctx.EndFrame(**dev, *frame).has_value());

    const Forward3DStats &st = pipe->Stats();
    CHECK(st.water_surfaces == 1u);
    CHECK(st.decals == 2u);
    CHECK(st.outline_targets == 1u);
    CHECK(st.particles_3d == 3u);
    CHECK(st.scene_snapshot_captured);
    CHECK(st.planar_reflection_rendered);
  }

  ctx.WaitIdle(**dev);
  scene.DestroyAll(**dev);
  pipe->Destroy();
  ctx.Destroy(**dev);
}
