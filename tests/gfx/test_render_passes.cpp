#include <doctest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <span>
#include <vector>

#include <mosaic/gfx/pass.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::gfx_3d;

static_assert(rhi::RenderingAttachment{}.clear_depth == kDepthClearFar,
              "RenderingAttachment default clear_depth drifted from convention.");

glm::mat4 MakeTestReverseZViewProj() {
  const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
                                     glm::vec3(0.0f, 1.0f, 0.0f));
  const glm::mat4 proj = ReverseZPerspective(glm::radians(90.0f), 1.0f, 1.0f, 100.0f);
  return proj * view;
}

} /* namespace */

TEST_SUITE("RenderPasses") {

  TEST_CASE("GpuCullPass GPU structs match cull.slang sizes and offsets") {
    CHECK(sizeof(GpuCullCommand) == 48u);
    CHECK(offsetof(GpuCullCommand, aabb_min) == 0u);
    CHECK(offsetof(GpuCullCommand, index_count) == 12u);
    CHECK(offsetof(GpuCullCommand, aabb_max) == 16u);
    CHECK(offsetof(GpuCullCommand, first_index) == 28u);
    CHECK(offsetof(GpuCullCommand, vertex_offset) == 32u);
    CHECK(offsetof(GpuCullCommand, first_instance) == 36u);
    CHECK(offsetof(GpuCullCommand, instance_count) == 40u);
    CHECK(offsetof(GpuCullCommand, padding) == 44u);

    CHECK(sizeof(GpuIndirectDrawCommand) == 20u);
    CHECK(offsetof(GpuIndirectDrawCommand, index_count) == 0u);
    CHECK(offsetof(GpuIndirectDrawCommand, instance_count) == 4u);
    CHECK(offsetof(GpuIndirectDrawCommand, first_index) == 8u);
    CHECK(offsetof(GpuIndirectDrawCommand, vertex_offset) == 12u);
    CHECK(offsetof(GpuIndirectDrawCommand, first_instance) == 16u);

    CHECK(sizeof(GpuCullPush) == 120u);
    CHECK(offsetof(GpuCullPush, planes) == 0u);
    CHECK(offsetof(GpuCullPush, commands_slot) == 96u);
    CHECK(offsetof(GpuCullPush, draws_slot) == 100u);
    CHECK(offsetof(GpuCullPush, batch_count) == 104u);
    CHECK(offsetof(GpuCullPush, use_hzb) == 108u);
    CHECK(offsetof(GpuCullPush, hzb_sampler_slot) == 112u);
    CHECK(offsetof(GpuCullPush, frame_slot) == 116u);
  }

  TEST_CASE("ExtractFrustumPlanesReverseZ produces 6 unit-length inward planes") {
    const glm::mat4 vp = MakeTestReverseZViewProj();
    const auto planes = ExtractFrustumPlanesReverseZ(vp);

    for (u32 i = 0u; i < 6u; ++i) {
      const f32 len = glm::length(glm::vec3(planes[i]));
      CHECK(len == doctest::Approx(1.0f).epsilon(1e-5f));
      /* Center of frustum at (0, 0, -10) must lie strictly inside every plane. */
      const f32 dist = glm::dot(glm::vec3(planes[i]), glm::vec3(0.0f, 0.0f, -10.0f)) + planes[i].w;
      CHECK(dist > 0.0f);
    }

    /* Far plane (index 4) at z = -100, inward normal +Z. */
    CHECK(planes[4].z == doctest::Approx(1.0f).epsilon(1e-5f));
    CHECK(planes[4].w == doctest::Approx(100.0f).epsilon(1e-3f));

    /* Near plane (index 5) at z = -1, inward normal -Z. */
    CHECK(planes[5].z == doctest::Approx(-1.0f).epsilon(1e-5f));
    CHECK(planes[5].w == doctest::Approx(-1.0f).epsilon(1e-4f));
  }

  TEST_CASE("IsAabbVisible accepts inside and straddling boxes and rejects "
            "outside boxes on all 6 planes") {
    const glm::mat4 vp = MakeTestReverseZViewProj();
    const auto planes = ExtractFrustumPlanesReverseZ(vp);

    /* Centered inside frustum. */
    CHECK(IsAabbVisible(planes, {-1.0f, -1.0f, -12.0f}, {1.0f, 1.0f, -8.0f}));

    /* Straddling the near plane (z = -1). */
    CHECK(IsAabbVisible(planes, {-0.5f, -0.5f, -2.0f}, {0.5f, 0.5f, 2.0f}));

    /* Straddling the far plane (z = -100). */
    CHECK(IsAabbVisible(planes, {-1.0f, -1.0f, -105.0f}, {1.0f, 1.0f, -95.0f}));

    /* Completely behind near plane (z > -1). */
    CHECK_FALSE(IsAabbVisible(planes, {-1.0f, -1.0f, 0.5f}, {1.0f, 1.0f, 3.0f}));

    /* Completely beyond far plane (z < -100). */
    CHECK_FALSE(IsAabbVisible(planes, {-1.0f, -1.0f, -120.0f}, {1.0f, 1.0f, -101.0f}));

    /* At z = -10 with 90 deg FOV and aspect 1, frustum spans x,y in [-10, 10]. */
    CHECK_FALSE(IsAabbVisible(planes, {-20.0f, -1.0f, -11.0f}, {-12.0f, 1.0f, -9.0f}));
    CHECK_FALSE(IsAabbVisible(planes, {12.0f, -1.0f, -11.0f}, {20.0f, 1.0f, -9.0f}));
    CHECK_FALSE(IsAabbVisible(planes, {-1.0f, -20.0f, -11.0f}, {1.0f, -12.0f, -9.0f}));
    CHECK_FALSE(IsAabbVisible(planes, {-1.0f, 12.0f, -11.0f}, {1.0f, 20.0f, -9.0f}));
  }

  TEST_CASE("TransformAabb computes tight world bounds for translation, scale, "
            "and 45-degree rotation") {
    const glm::vec3 local_min{-1.0f, -1.0f, -1.0f};
    const glm::vec3 local_max{1.0f, 1.0f, 1.0f};

    /* Translation + non-uniform scale. */
    const glm::mat4 trs = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, -2.0f, 3.0f)) *
                          glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 3.0f, 0.5f));
    const auto [t_min, t_max] = TransformAabb(local_min, local_max, trs);
    CHECK(t_min.x == doctest::Approx(3.0f).epsilon(1e-5f));
    CHECK(t_min.y == doctest::Approx(-5.0f).epsilon(1e-5f));
    CHECK(t_min.z == doctest::Approx(2.5f).epsilon(1e-5f));
    CHECK(t_max.x == doctest::Approx(7.0f).epsilon(1e-5f));
    CHECK(t_max.y == doctest::Approx(1.0f).epsilon(1e-5f));
    CHECK(t_max.z == doctest::Approx(3.5f).epsilon(1e-5f));

    /* 45-degree Y rotation of unit cube expands X/Z extents to sqrt(2). */
    const glm::mat4 rot =
        glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const auto [r_min, r_max] = TransformAabb(local_min, local_max, rot);
    const f32 sqrt2 = std::sqrt(2.0f);
    CHECK(r_min.x == doctest::Approx(-sqrt2).epsilon(1e-5f));
    CHECK(r_min.y == doctest::Approx(-1.0f).epsilon(1e-5f));
    CHECK(r_min.z == doctest::Approx(-sqrt2).epsilon(1e-5f));
    CHECK(r_max.x == doctest::Approx(sqrt2).epsilon(1e-5f));
    CHECK(r_max.y == doctest::Approx(1.0f).epsilon(1e-5f));
    CHECK(r_max.z == doctest::Approx(sqrt2).epsilon(1e-5f));
  }

  TEST_CASE("render_passes structs match shader ABI sizes") {
    CHECK(sizeof(FrameUniforms) == 736u);
    CHECK(sizeof(ForwardDrawPush) == 128u);
    CHECK(kForwardFlagSkipShadowReceive == 1u);
    CHECK(kForwardFlagSkipFog == 2u);
  }

  TEST_CASE("GpuCullPass lifecycle, custom batches, and layer filtering "
            "work on Null RHI") {
    auto dev_res = rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping GpuCullPass RHI test (no headless device available): ",
              dev_res.error().message);
      return;
#endif
    }

    auto &device = **dev_res;

    const mosaic::test::StubShaders shaders;

    /* Invalid arguments are rejected cleanly. */
    CHECK_FALSE(
        GpuCullPass::Create(device, shaders.Get(), {.shader_path = "", .max_commands = 64u}));
    CHECK_FALSE(GpuCullPass::Create(device, shaders.Get(), {.max_commands = 0u}));
    CHECK_FALSE(
        GpuCullPass::Create(device, shaders.Get(), {.shader_path = "nonexistent_cull.spv"}));

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    auto pass_res = GpuCullPass::Create(device, shaders.Get(), {.max_commands = 16u});
    REQUIRE(pass_res.has_value());

    GpuCullPass pass = std::move(*pass_res);
    CHECK(pass.IsValid());
    CHECK(pass.MaxCommands() == 16u);
    CHECK(pass.LastBatchCount() == 0u);
    CHECK(static_cast<bool>(pass.IndirectBuffer()));
    CHECK(static_cast<bool>(pass.CommandsBuffer()));
    const rhi::PipelineHandle default_pipe = pass.Pipeline();
    CHECK(static_cast<bool>(default_pipe));

    /* Custom pipeline override and revert. */
    const rhi::PipelineHandle fake_custom = rhi::PipelineHandle::FromBits(0xDEADBEEFu);
    pass.SetCustomPipeline(fake_custom);
    CHECK(pass.Pipeline() == fake_custom);
    pass.SetCustomPipeline(rhi::PipelineHandle{});
    CHECK(pass.Pipeline() == default_pipe);

    /* A custom command batch is culled when no scene is given. */
    const glm::mat4 vp = MakeTestReverseZViewProj();
    std::array<GpuCullCommand, 2> custom_cmds{};
    custom_cmds[0].aabb_min = {-1.0f, -1.0f, -10.0f};
    custom_cmds[0].aabb_max = {1.0f, 1.0f, -8.0f};
    custom_cmds[0].index_count = 36u;
    custom_cmds[1].aabb_min = {50.0f, 50.0f, 50.0f};
    custom_cmds[1].aabb_max = {52.0f, 52.0f, 52.0f};
    custom_cmds[1].index_count = 36u;

    gfx::RenderContext ctx;
    REQUIRE(ctx.Initialize(device, {.width = 64u, .height = 64u, .create_swapchain = false}));
    u32 submitted = 0u;
    {
      auto frame = ctx.BeginFrame(device);
      REQUIRE(frame.has_value());
      const auto indirect = pass.AddToGraph(
          *frame, {.commands = custom_cmds, .view_proj = vp, .out_submitted = &submitted});
      CHECK(indirect.IsValid());
      /* A pass whose output nothing reads is culled from the graph. */
      frame->AddPass("Consume")
          .ReadBuffer(indirect, mosaic::rhi::PipelineStage::VertexShader)
          .SideEffect(true)
          .Execute([](mosaic::gfx::RenderPassCtx &) -> mosaic::VoidResult { return {}; });
      REQUIRE(ctx.EndFrame(device, *frame));
    }
    CHECK(submitted == 2u);
    CHECK(pass.LastBatchCount() == 2u);

    /* GpuScene GPU-driven cull with layer_mask filtering. */
    GpuScene scene;
    GpuMesh stub_mesh{};
    stub_mesh.vertex_buffer = rhi::BufferHandle::FromBits(1u);
    stub_mesh.index_buffer = rhi::BufferHandle::FromBits(2u);
    stub_mesh.vertex_count = 8u;
    stub_mesh.index_count = 36u;
    stub_mesh.aabb_min = {-0.5f, -0.5f, -0.5f};
    stub_mesh.aabb_max = {0.5f, 0.5f, 0.5f};
    stub_mesh.owns_buffers = false;
    auto mesh_id_res = scene.RegisterExternalMesh(stub_mesh);
    REQUIRE(mesh_id_res.has_value());

    RenderObject obj_layer1{};
    obj_layer1.mesh = *mesh_id_res;
    obj_layer1.layer_mask = 1u << 0u;
    obj_layer1.model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -10.0f));
    scene.Submit(obj_layer1);

    RenderObject obj_layer2{};
    obj_layer2.mesh = *mesh_id_res;
    obj_layer2.layer_mask = 1u << 1u;
    obj_layer2.model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -20.0f));
    scene.Submit(obj_layer2);

    {
      auto frame = ctx.BeginFrame(device);
      REQUIRE(frame.has_value());
      const auto indirect = pass.AddToGraph(
          *frame,
          {.scene = &scene, .view_proj = vp, .layer_mask = 1u << 0u, .out_submitted = &submitted});
      CHECK(indirect.IsValid());
      frame->AddPass("Consume")
          .ReadBuffer(indirect, mosaic::rhi::PipelineStage::VertexShader)
          .SideEffect(true)
          .Execute([](mosaic::gfx::RenderPassCtx &) -> mosaic::VoidResult { return {}; });
      REQUIRE(ctx.EndFrame(device, *frame));
    }
    CHECK(submitted == 1u);
    CHECK(pass.LastBatchCount() == 1u);

    ctx.Destroy(device);
    pass.Destroy();
    CHECK_FALSE(pass.IsValid());
    CHECK(pass.MaxCommands() == 0u);
    CHECK(pass.LastBatchCount() == 0u);
#endif
  }

  TEST_CASE("ComputeTaaJitterNdc and FrameUniforms fluent helpers match ABI layout") {
    CHECK(HaltonSequence(1u, 2u) == doctest::Approx(0.5f));
    CHECK(HaltonSequence(2u, 2u) == doctest::Approx(0.25f));
    CHECK(HaltonSequence(1u, 3u) == doctest::Approx(1.0f / 3.0f));

    const glm::vec2 j0 = ComputeTaaJitterNdc(0u, 1280u, 720u);
    CHECK(j0.x == doctest::Approx(0.0f));
    CHECK(std::fabs(j0.y) <= (1.0f / 720.0f));
    CHECK(ComputeTaaJitterNdc(16u, 1280u, 720u) == j0);

    const glm::mat4 proj = ReverseZPerspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
    const glm::mat4 jproj = ApplyTaaJitter(proj, glm::vec2(0.002f, -0.003f));
    CHECK(jproj[2][0] == doctest::Approx(proj[2][0] - 0.002f));
    CHECK(jproj[2][1] == doctest::Approx(proj[2][1] + 0.003f));

    /* The image moves by the jitter at every depth, without a perspective divide too. */
    const glm::mat4 ortho = ReverseZOrtho(-4.0f, 4.0f, -3.0f, 3.0f, 0.1f, 50.0f);
    for (const glm::mat4 &base : {proj, ortho}) {
      const glm::mat4 shifted = ApplyTaaJitter(base, glm::vec2(0.002f, -0.003f));
      for (const f32 z : {-1.0f, -40.0f}) {
        const glm::vec4 point{0.5f, -0.25f, z, 1.0f};
        const glm::vec4 a = base * point;
        const glm::vec4 b = shifted * point;
        CHECK(b.x / b.w - a.x / a.w == doctest::Approx(0.002f).epsilon(0.01));
        CHECK(b.y / b.w - a.y / a.w == doctest::Approx(-0.003f).epsilon(0.01));
      }
    }

    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f),
                                       glm::vec3(0.0f, 1.0f, 0.0f));
    CascadeShadowData cascades{};
    cascades.split_depths = {10.0f, 25.0f, 60.0f, 150.0f};
    cascades.texel_sizes = {0.01f, 0.03f, 0.08f, 0.20f};

    FrameUniforms ubo{};
    ubo.SetCamera(view, proj, {0.0f, 1.0f, 5.0f}, 0.012f)
        .SetExposure(1.1f)
        .SetSun({0.5f, 0.8f, 0.3f}, {1.0f, 0.9f, 0.8f}, 3.5f)
        .SetShadows(cascades, 7u, 8u, 2048u, kShadowModeCsm4)
        .SetOutputMode(rhi::Format::B8G8R8A8_UNORM_SRGB, false)
        .SetClustered(0.1f, 200.0f, 1280u, 720u, 11u, 12u, 13u, true)
        .SetIbl(21u, 22u, 6u, 23u)
        .SetSsao(31u, 32u, 0.5f)
        .SetVelocitySlot(41u)
        .SetClipPlane({0.0f, 1.0f, 0.0f, -2.0f});

    CHECK(ubo.cam_pos.w == doctest::Approx(0.012f));
    CHECK(ubo.sun_dir.w == doctest::Approx(3.5f));
    CHECK(ubo.sun_color.w == doctest::Approx(1.1f));
    CHECK(ubo.slots.x == 7u);
    CHECK(ubo.slots.y == 8u);
    CHECK(ubo.slots.z == kOutputModeLdrSrgb);
    CHECK(ubo.slots.w == kShadowModeCsm4);
    CHECK(ubo.cluster_slots == glm::uvec4(11u, 12u, 13u, 1u));
    CHECK(ubo.ibl_slots == glm::uvec4(21u, 22u, 6u, 23u));
    CHECK(ubo.post_slots.x == 31u);
    CHECK((ubo.post_slots.y & 0xFFFFu) == 32u);
    CHECK((ubo.post_slots.y >> 16u) == 32768u);
    CHECK(ubo.post_slots.z == 2048u);
    CHECK(ubo.post_slots.w == 41u);
    CHECK(ubo.clip_plane == glm::vec4(0.0f, 1.0f, 0.0f, -2.0f));
    ubo.SetOutputMode(rhi::Format::R8G8B8A8_UNORM, true);
    CHECK(ubo.slots.z == kOutputModeLinearHdr);
    ubo.SetSsao(0u, 32u, 0.8f);
    CHECK(ubo.post_slots.y == 0u);
  }

} /* TEST_SUITE("RenderPasses") */