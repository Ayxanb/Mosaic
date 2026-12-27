#include <doctest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <span>

#include <mosaic/gfx/pass.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/post_process_pass.hpp>
#include <mosaic/gfx_3d/ssao_pass.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::gfx_3d;

f32 ReverseZDepthForViewZ(f32 view_z, const glm::mat4 &proj) {
  const glm::vec4 clip = proj * glm::vec4(0.0f, 0.0f, view_z, 1.0f);
  return clip.z / clip.w;
}

} /* namespace */

TEST_SUITE("SsaoPass") {

  TEST_CASE("SsaoPush and SsaoBlurPush match shader ABI sizes and offsets") {
    CHECK(sizeof(SsaoPush) == 112u);
    CHECK(sizeof(SsaoPush) <= rhi::MaxPushConstants);
    CHECK(offsetof(SsaoPush, inv_proj) == 0u);
    CHECK(offsetof(SsaoPush, proj_params) == 64u);
    CHECK(offsetof(SsaoPush, ao_params) == 80u);
    CHECK(offsetof(SsaoPush, inv_resolution) == 96u);
    CHECK(offsetof(SsaoPush, depth_tex_slot) == 104u);
    CHECK(offsetof(SsaoPush, sampler_slot) == 108u);

    CHECK(sizeof(SsaoBlurPush) == 32u);
    CHECK(sizeof(SsaoBlurPush) <= rhi::MaxPushConstants);
    CHECK(offsetof(SsaoBlurPush, inv_resolution) == 0u);
    CHECK(offsetof(SsaoBlurPush, depth_sigma) == 8u);
    CHECK(offsetof(SsaoBlurPush, pad) == 12u);
    CHECK(offsetof(SsaoBlurPush, raw_ao_slot) == 16u);
    CHECK(offsetof(SsaoBlurPush, depth_tex_slot) == 20u);
    CHECK(offsetof(SsaoBlurPush, sampler_slot) == 24u);
    CHECK(offsetof(SsaoBlurPush, blur_direction) == 28u);
  }

  TEST_CASE("ReconstructViewPosReverseZ matches Reverse-Z depths and all 4 "
            "Vulkan negative-height viewport corners") {
    const f32 z_near = 0.5f;
    const f32 z_far = 200.0f;
    const f32 fovy = glm::radians(90.0f);
    const f32 aspect = 2.0f;
    const glm::mat4 proj = ReverseZPerspective(fovy, aspect, z_near, z_far);
    const glm::mat4 inv_proj = glm::inverse(proj);

    /* Center pixel at near (depth = 1.0), mid (view z = -10.0), and far
     * (depth = 0.0). */
    const glm::vec3 p_near = ReconstructViewPosReverseZ(glm::vec2(0.5f, 0.5f), 1.0f, inv_proj);
    CHECK(p_near.x == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(p_near.y == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(p_near.z == doctest::Approx(-z_near).epsilon(1e-4f));

    const f32 mid_z = -10.0f;
    const f32 mid_depth = ReverseZDepthForViewZ(mid_z, proj);
    const glm::vec3 p_mid = ReconstructViewPosReverseZ(glm::vec2(0.5f, 0.5f), mid_depth, inv_proj);
    CHECK(p_mid.x == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(p_mid.y == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(p_mid.z == doctest::Approx(mid_z).epsilon(1e-4f));

    const glm::vec3 p_far = ReconstructViewPosReverseZ(glm::vec2(0.5f, 0.5f), 0.0f, inv_proj);
    CHECK(p_far.x == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(p_far.y == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(p_far.z == doctest::Approx(-z_far).epsilon(1e-2f));

    /* At z = -10 with 90-degree vertical FOV and aspect 2.0:
     * half_h = 10 * tan(45 deg) = 10.0, half_w = 20.0.
     * Vulkan negative-height viewport:
     *   UV (0, 0) top-left     -> NDC (-1, +1) -> view (-20, +10, -10)
     *   UV (1, 0) top-right    -> NDC (+1, +1) -> view (+20, +10, -10)
     *   UV (0, 1) bottom-left  -> NDC (-1, -1) -> view (-20, -10, -10)
     *   UV (1, 1) bottom-right -> NDC (+1, -1) -> view (+20, -10, -10) */
    const glm::vec3 tl = ReconstructViewPosReverseZ(glm::vec2(0.0f, 0.0f), mid_depth, inv_proj);
    CHECK(tl.x == doctest::Approx(-20.0f).epsilon(1e-3f));
    CHECK(tl.y == doctest::Approx(10.0f).epsilon(1e-3f));
    CHECK(tl.z == doctest::Approx(mid_z).epsilon(1e-3f));

    const glm::vec3 tr = ReconstructViewPosReverseZ(glm::vec2(1.0f, 0.0f), mid_depth, inv_proj);
    CHECK(tr.x == doctest::Approx(20.0f).epsilon(1e-3f));
    CHECK(tr.y == doctest::Approx(10.0f).epsilon(1e-3f));
    CHECK(tr.z == doctest::Approx(mid_z).epsilon(1e-3f));

    const glm::vec3 bl = ReconstructViewPosReverseZ(glm::vec2(0.0f, 1.0f), mid_depth, inv_proj);
    CHECK(bl.x == doctest::Approx(-20.0f).epsilon(1e-3f));
    CHECK(bl.y == doctest::Approx(-10.0f).epsilon(1e-3f));
    CHECK(bl.z == doctest::Approx(mid_z).epsilon(1e-3f));

    const glm::vec3 br = ReconstructViewPosReverseZ(glm::vec2(1.0f, 1.0f), mid_depth, inv_proj);
    CHECK(br.x == doctest::Approx(20.0f).epsilon(1e-3f));
    CHECK(br.y == doctest::Approx(-10.0f).epsilon(1e-3f));
    CHECK(br.z == doctest::Approx(mid_z).epsilon(1e-3f));
  }

  /* The stub shaders have no body, which real drivers do not survive. */
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  TEST_CASE("SsaoPass lifecycle, EnsureSize, Record, and custom pipeline "
            "overrides work on Null RHI") {
    auto dev_res = rhi::RhiDevice::Create({.presentation_window = {}, .validation = false});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping SsaoPass RHI test (no headless device available): ",
              dev_res.error().message);
      return;
#endif
    }

    auto &device = **dev_res;

    const mosaic::test::StubShaders shaders;

    /* Invalid shader paths are rejected cleanly. */
    SsaoDesc bad_desc{};
    bad_desc.ssao_vert_path = "";
    CHECK_FALSE(SsaoPass::Create(device, shaders.Get(), bad_desc).has_value());

    auto pass_res = SsaoPass::Create(device, shaders.Get());
    REQUIRE(pass_res.has_value());

    SsaoPass pass = std::move(*pass_res);
    CHECK(pass.IsValid());
    CHECK(pass.Width() == 0u);
    CHECK(pass.Height() == 0u);
    CHECK_FALSE(static_cast<bool>(pass.OutputTexture()));

    /* Custom SSAO and blur pipeline overrides and revert. */
    const rhi::PipelineHandle default_ssao = pass.SsaoPipeline();
    const rhi::PipelineHandle default_blur = pass.BlurPipeline();
    const rhi::PipelineHandle custom_ssao = rhi::PipelineHandle::FromBits(0xCAFE0001u);
    const rhi::PipelineHandle custom_blur = rhi::PipelineHandle::FromBits(0xCAFE0002u);

    pass.SetCustomSsaoPipeline(custom_ssao);
    pass.SetCustomBlurPipeline(custom_blur);
    CHECK(pass.SsaoPipeline() == custom_ssao);
    CHECK(pass.BlurPipeline() == custom_blur);

    pass.SetCustomSsaoPipeline(rhi::PipelineHandle{});
    pass.SetCustomBlurPipeline(rhi::PipelineHandle{});
    CHECK(pass.SsaoPipeline() == default_ssao);
    CHECK(pass.BlurPipeline() == default_blur);

    gfx::RenderContext ctx;
    REQUIRE(ctx.Initialize(device, {.width = 640u, .height = 360u, .create_swapchain = false}));
    const glm::mat4 proj = ReverseZPerspective(glm::radians(60.0f), 640.0f / 360.0f, 0.1f, 200.0f);

    /* Disabled settings add nothing and allocate nothing; half and full resolution follow the
     * frame size. */
    const auto run = [&](bool enabled, bool half_res) {
      auto frame = ctx.BeginFrame(device);
      REQUIRE(frame.has_value());
      const auto depth = frame->Target("SceneDepth", rhi::Format::D32_FLOAT);
      const auto ao = pass.AddToGraph(
          *frame,
          {.depth = depth, .proj = proj, .settings = {.half_res = half_res, .enabled = enabled}});
      CHECK(ao.IsValid() == enabled);
      REQUIRE(ctx.EndFrame(device, *frame));
    };
    run(false, true);
    CHECK_FALSE(static_cast<bool>(pass.OutputTexture()));
    run(true, true);
    CHECK(pass.Width() == 320u);
    CHECK(pass.Height() == 180u);
    CHECK(static_cast<bool>(pass.OutputTexture()));
    run(true, false);
    CHECK(pass.Width() == 640u);
    CHECK(pass.Height() == 360u);

    ctx.Destroy(device);
    pass.Destroy();
    CHECK_FALSE(pass.IsValid());
    CHECK(pass.Width() == 0u);
    CHECK(pass.Height() == 0u);
    CHECK_FALSE(static_cast<bool>(pass.OutputTexture()));
    CHECK(pass.OutputBindlessSlot() == 0u);
  }
#endif

} /* TEST_SUITE("SsaoPass") */
