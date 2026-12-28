#include <doctest.h>

#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include <mosaic/gfx_3d/clustered_lighting.hpp>
#include <mosaic/gfx_3d/debug_draw.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/hud_renderer.hpp>
#include <mosaic/gfx_3d/post_process_pass.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/gfx_3d/ssao_pass.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "test_stub_shaders.hpp"

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL

namespace {

using namespace mosaic;
using namespace mosaic::gfx;
using namespace mosaic::gfx_3d;

constexpr rhi::Format kColor = rhi::Format::R16G16B16A16_FLOAT;
constexpr rhi::Format kDepth = rhi::Format::D32_FLOAT;

/* Headless device, context, stub shaders, and a one-mesh scene. */
struct Rig {
  std::unique_ptr<rhi::RhiDevice> device;
  RenderContext ctx;
  test::StubShaders shaders;
  GpuScene scene;

  Rig() {
    auto created = rhi::RhiDevice::Create({});
    REQUIRE(created.has_value());
    device = std::move(*created);
    REQUIRE(ctx.Initialize(*device, {.width = 64u, .height = 64u, .create_swapchain = false}));

    assets::LoadedMesh mesh{};
    mesh.vertices = {{.px = 0.0f, .py = 0.0f, .pz = -5.0f, .ny = 1.0f},
                     {.px = 1.0f, .py = 0.0f, .pz = -5.0f, .ny = 1.0f},
                     {.px = 0.0f, .py = 1.0f, .pz = -5.0f, .ny = 1.0f}};
    mesh.indices = {0u, 1u, 2u};
    const auto mesh_res = scene.UploadMesh(*device, mesh);
    const auto material_res = scene.CreateMaterial({});
    REQUIRE(mesh_res.has_value());
    REQUIRE(material_res.has_value());
    scene.Submit({.mesh = *mesh_res, .material = *material_res});
  }

  Rig(const Rig &) = delete;
  Rig &operator=(const Rig &) = delete;

  ~Rig() {
    ctx.WaitIdle(*device);
    scene.DestroyAll(*device);
    ctx.Destroy(*device);
  }

  /* Runs one frame and requires it to compile, record and submit. */
  template <typename Fn> void Frame(Fn &&fn) {
    auto frame = ctx.BeginFrame(*device);
    REQUIRE(frame.has_value());
    REQUIRE_FALSE(frame->IsSkipped());
    fn(*frame);
    const auto ended = ctx.EndFrame(*device, *frame);
    REQUIRE_MESSAGE(ended.has_value(), (ended.has_value() ? "" : ended.error().message));
  }
};

/* Declares a producer so later reads of a transient target are well formed. */
GraphHandle Produced(FrameBuilder &frame, const char *name, rhi::Format format) {
  const GraphHandle handle = frame.Target(name, format);
  const bool depth = format == kDepth;
  frame.AddPass(std::string("Produce") + name)
      .Write(handle,
             depth ? rhi::ImageLayout::DepthStencilAttachment : rhi::ImageLayout::ColorAttachment,
             depth ? rhi::PipelineStage::DepthStencil : rhi::PipelineStage::ColorOutput)
      .Execute([](RenderPassCtx &) -> VoidResult { return {}; });
  return handle;
}

/* Keeps whatever produced handle from being culled. */
void Consume(FrameBuilder &frame, GraphHandle handle, bool buffer = false) {
  auto pass = frame.AddPass("Consume");
  if (buffer) {
    pass.ReadBuffer(handle, rhi::PipelineStage::VertexShader);
  } else {
    pass.Read(handle, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader);
  }
  pass.SideEffect(true).Execute([](RenderPassCtx &) -> VoidResult { return {}; });
}

/* Create, add to graph, resize, move, and destroy twice. add(pass, frame) declares the inputs,
 * calls pass.AddToGraph, and returns its result. */
template <typename Pass, typename Add>
void CheckContract(Rig &rig, Result<Pass> created, Add add, bool buffer_output = false) {
  static_assert(!std::is_copy_constructible_v<Pass>);
  static_assert(!std::is_copy_assignable_v<Pass>);
  static_assert(std::is_nothrow_move_constructible_v<Pass>);
  static_assert(std::is_nothrow_move_assignable_v<Pass>);

  REQUIRE_MESSAGE(created.has_value(), (created.has_value() ? "" : created.error().message));
  Pass pass = std::move(*created);
  CHECK(pass.IsValid());

  const auto run = [&](Pass &target) {
    rig.Frame([&](FrameBuilder &frame) {
      const GraphHandle out = add(target, frame);
      CHECK(out.IsValid());
      Consume(frame, out, buffer_output);
    });
    CHECK(rig.ctx.LastFrameGraph().Compiled().culled_pass_indices.empty());
  };

  run(pass);
  REQUIRE(rig.ctx.Resize(*rig.device, 128u, 96u));
  run(pass);
  REQUIRE(rig.ctx.Resize(*rig.device, 64u, 64u));
  run(pass);

  Pass moved = std::move(pass);
  CHECK_FALSE(pass.IsValid());
  CHECK(moved.IsValid());
  run(moved);
  rig.Frame([&](FrameBuilder &frame) { CHECK_FALSE(add(pass, frame).IsValid()); });

  pass = std::move(moved);
  CHECK(pass.IsValid());
  CHECK_FALSE(moved.IsValid());

  pass.Destroy();
  CHECK_FALSE(pass.IsValid());
  pass.Destroy();
  moved.Destroy();
  rig.Frame([&](FrameBuilder &frame) { CHECK_FALSE(add(pass, frame).IsValid()); });
}

const glm::mat4 kView =
    glm::lookAt(glm::vec3{0.0f}, glm::vec3{0.0f, 0.0f, -1.0f}, glm::vec3{0.0f, 1.0f, 0.0f});

glm::mat4 Projection() { return ReverseZPerspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f); }

} /* namespace */

TEST_SUITE("PassContract") {

  TEST_CASE("CascadeShadowPass, direct and GPU-driven") {
    Rig rig;
    const CascadeShadowData cascades = ComputeCascadeMatrices(
        kView, glm::radians(60.0f), 1.0f, 0.1f, 50.0f, glm::vec3{0.3f, -1.0f, 0.2f}, 256u);
    CheckContract(
        rig,
        CascadeShadowPass::Create(*rig.device, rig.shaders.Get(), {.cascade_resolution = 256u}),
        [&](CascadeShadowPass &pass, FrameBuilder &frame) {
          return pass.AddToGraph(frame, {.scene = &rig.scene, .cascades = cascades});
        });

    auto cull = GpuCullPass::Create(*rig.device, rig.shaders.Get());
    REQUIRE(cull.has_value());
    CheckContract(
        rig,
        CascadeShadowPass::Create(*rig.device, rig.shaders.Get(), {.cascade_resolution = 256u}),
        [&](CascadeShadowPass &pass, FrameBuilder &frame) {
          return pass.AddToGraph(frame,
                                 {.scene = &rig.scene, .cascades = cascades, .cull = &*cull});
        });
  }

  TEST_CASE("GPU-driven shadows survive frames that outgrow the indirect buffer") {
    Rig rig;
    const CascadeShadowData cascades = ComputeCascadeMatrices(
        kView, glm::radians(60.0f), 1.0f, 0.1f, 50.0f, glm::vec3{0.3f, -1.0f, 0.2f}, 256u);
    auto cull = GpuCullPass::Create(*rig.device, rig.shaders.Get(), {.max_commands = 64u});
    REQUIRE(cull.has_value());
    auto shadows =
        CascadeShadowPass::Create(*rig.device, rig.shaders.Get(), {.cascade_resolution = 256u});
    REQUIRE(shadows.has_value());

    /* Four commands per caster: 16 fill the buffer, 17 and 100 outgrow it. */
    const RenderObject caster = rig.scene.Queue().front();
    for (const u32 casters : {16u, 17u, 100u}) {
      CAPTURE(casters);
      while (rig.scene.Queue().size() < casters)
        rig.scene.Submit(caster);
      rig.Frame([&](FrameBuilder &frame) {
        Consume(frame, shadows->AddToGraph(
                           frame, {.scene = &rig.scene, .cascades = cascades, .cull = &*cull}));
      });
      CHECK(cull->LastBatchCount() == casters * 4u);
      CHECK(cull->MaxCommands() >= casters * 4u);
    }
  }

  TEST_CASE("ForwardPbrPass and SkyDomePass") {
    Rig rig;
    auto ubo = FrameUniformBuffer::Create(*rig.device);
    REQUIRE(ubo.has_value());
    CheckContract(rig, ForwardPbrPass::Create(*rig.device, rig.shaders.Get()),
                  [&](ForwardPbrPass &pass, FrameBuilder &frame) {
                    REQUIRE(ubo->Update(frame, FrameUniforms{}));
                    return pass.AddToGraph(frame, {.scene = &rig.scene,
                                                   .frame_ubo = ubo->Current(),
                                                   .color_target = frame.Target("Color", kColor),
                                                   .depth_target = frame.Target("Depth", kDepth)});
                  });
    CheckContract(rig, SkyDomePass::Create(*rig.device, rig.shaders.Get()),
                  [&](SkyDomePass &pass, FrameBuilder &frame) {
                    return pass.AddToGraph(frame, {.color_target = Produced(frame, "Color", kColor),
                                                   .depth_target = Produced(frame, "Depth", kDepth),
                                                   .frame_ubo = ubo->Current()});
                  });
  }

  TEST_CASE("GpuCullPass") {
    Rig rig;
    CheckContract(
        rig, GpuCullPass::Create(*rig.device, rig.shaders.Get()),
        [&](GpuCullPass &pass, FrameBuilder &frame) {
          return pass.AddToGraph(frame, {.scene = &rig.scene, .view_proj = Projection() * kView});
        },
        true);
  }

  TEST_CASE("DepthVelocityPass and HzbPyramidPass size their targets from the frame") {
    Rig rig;
    auto cull = GpuCullPass::Create(*rig.device, rig.shaders.Get());
    REQUIRE(cull.has_value());
    CheckContract(rig, DepthVelocityPass::Create(*rig.device, rig.shaders.Get()),
                  [&](DepthVelocityPass &pass, FrameBuilder &frame) {
                    const GraphHandle indirect = cull->AddToGraph(
                        frame, {.scene = &rig.scene, .view_proj = Projection() * kView});
                    return pass.AddToGraph(frame, {.cull_pass = &*cull,
                                                   .cull_indirect = indirect,
                                                   .depth_target = frame.Target("Depth", kDepth)});
                  });

    auto hzb = HzbPyramidPass::Create(*rig.device, rig.shaders.Get());
    REQUIRE(hzb.has_value());
    rig.Frame([&](FrameBuilder &frame) {
      CHECK_FALSE(hzb->BuildCullInput(frame, glm::mat4{1.0f}, true).valid);
      CHECK(hzb->AddToGraph(frame, {.depth = Produced(frame, "Depth", kDepth)}).IsValid());
    });
    rig.Frame([&](FrameBuilder &frame) {
      CHECK(hzb->BuildCullInput(frame, glm::mat4{1.0f}, true).valid);
      CHECK_FALSE(hzb->BuildCullInput(frame, glm::mat4{1.0f}, false).valid);
    });
    /* A pyramid built for another size must not be used for occlusion. */
    REQUIRE(rig.ctx.Resize(*rig.device, 128u, 96u));
    rig.Frame([&](FrameBuilder &frame) {
      CHECK_FALSE(hzb->BuildCullInput(frame, glm::mat4{1.0f}, true).valid);
    });
    CheckContract(rig, std::move(hzb), [&](HzbPyramidPass &pass, FrameBuilder &frame) {
      return pass.AddToGraph(frame, {.depth = Produced(frame, "Depth", kDepth)});
    });
  }

  TEST_CASE("GpuCullPass zeroes the draw counts it uses before dispatching") {
    Rig rig;
    rhi::RhiDevice &dev = *rig.device;
    auto cull = GpuCullPass::Create(dev, rig.shaders.Get());
    REQUIRE(cull.has_value());
    const auto run = [&] {
      rig.Frame([&](FrameBuilder &frame) {
        Consume(frame,
                cull->AddToGraph(frame, {.scene = &rig.scene, .view_proj = Projection() * kView}),
                true);
      });
    };
    const auto submit = [&](auto &&record) {
      auto enc = dev.BeginCommands(rhi::QueueType::Graphics);
      REQUIRE(enc.has_value());
      record(*enc);
      REQUIRE(dev.Submit(std::move(*enc)).has_value());
    };
    /* Poison every buffer of the ring. */
    for (u32 i = 0u; i < 3u; ++i) {
      run();
      submit([&](rhi::CommandEncoder &enc) {
        REQUIRE(enc.FillBuffer(cull->DrawCountBuffer(), 0u, rhi::WholeSize, ~0u).has_value());
      });
    }
    run();
    auto readback = dev.CreateBuffer({.size = 4u,
                                      .usage = rhi::BufferUsage::TransferDestination,
                                      .memory = rhi::MemoryAccess::Readback});
    REQUIRE(readback.has_value());
    submit([&](rhi::CommandEncoder &enc) {
      REQUIRE(enc.CopyBuffer(cull->DrawCountBuffer(), *readback, {.size = 4u}).has_value());
    });
    auto bytes = dev.MapBuffer(*readback);
    REQUIRE(bytes.has_value());
    u32 count = ~0u;
    std::memcpy(&count, bytes->data(), sizeof(count));
    CHECK(count == 0u);
    REQUIRE(dev.Destroy(*readback).has_value());
  }

  TEST_CASE("HZB and bloom each use one mipped texture with a view per level") {
    Rig rig;
    rhi::RhiDevice &dev = *rig.device;
    const auto has_levels = [&](rhi::TextureHandle texture, u32 levels) {
      CHECK(dev.CreateTextureView({.texture = texture, .first_mip = levels - 1u}).has_value());
      CHECK_FALSE(dev.CreateTextureView({.texture = texture, .first_mip = levels}).has_value());
    };
    auto hzb = HzbPyramidPass::Create(dev, rig.shaders.Get());
    auto post = HdrPostProcessPass::Create(dev, rig.shaders.Get());
    REQUIRE(hzb.has_value());
    REQUIRE(post.has_value());
    rig.Frame([&](FrameBuilder &frame) {
      const GraphHandle pyramid =
          hzb->AddToGraph(frame, {.depth = Produced(frame, "Depth", kDepth)});
      REQUIRE(pyramid.IsValid());
      CHECK(hzb->MipCount() == 6u); /* 32x32 and below */
      has_levels(frame.Texture(pyramid), 6u);
      const GpuHzbInput input = hzb->BuildCullInput(frame, glm::mat4{1.0f}, true);
      CHECK(input.mip_slots[0] == frame.BindlessSlot(pyramid));
      for (u32 i = 0u; i < input.mip_count; ++i) {
        for (u32 j = 0u; j < i; ++j) {
          CHECK(input.mip_slots[i] != input.mip_slots[j]);
        }
      }
      Consume(frame, post->AddToGraph(frame, {.hdr_color = Produced(frame, "Hdr", kColor),
                                              .destination = frame.Target(
                                                  "Out", rhi::Format::B8G8R8A8_UNORM_SRGB)}));
    });
    CHECK(post->BloomLevels() == 5u);
    has_levels(post->BloomTexture(), 5u);
  }

  TEST_CASE("SsaoPass") {
    Rig rig;
    CheckContract(rig, SsaoPass::Create(*rig.device, rig.shaders.Get()),
                  [&](SsaoPass &pass, FrameBuilder &frame) {
                    return pass.AddToGraph(
                        frame, {.depth = Produced(frame, "Depth", kDepth), .proj = Projection()});
                  });
  }

  TEST_CASE("HdrPostProcessPass with and without TAA, bloom and FXAA") {
    Rig rig;
    for (const bool all : {false, true}) {
      HdrPostProcessSettings settings{};
      settings.bloom_enabled = all;
      settings.taa_enabled = all;
      settings.fxaa_enabled = all;
      CheckContract(rig, HdrPostProcessPass::Create(*rig.device, rig.shaders.Get()),
                    [&](HdrPostProcessPass &pass, FrameBuilder &frame) {
                      return pass.AddToGraph(frame, {.hdr_color = Produced(frame, "Hdr", kColor),
                                                     .destination = frame.Target(
                                                         "Out", rhi::Format::B8G8R8A8_UNORM_SRGB),
                                                     .depth = Produced(frame, "Depth", kDepth),
                                                     .settings = settings});
                    });
    }
  }

  TEST_CASE("ClusteredLightingPass") {
    Rig rig;
    const std::array<GpuLight, 1> lights{
        GpuLight::Point({0.0f, 1.0f, -4.0f}, 6.0f, {1.0f, 1.0f, 1.0f}, 2.0f)};
    CheckContract(
        rig, ClusteredLightingPass::Create(*rig.device, rig.shaders.Get()),
        [&](ClusteredLightingPass &pass, FrameBuilder &frame) {
          return pass.AddToGraph(frame, {.lights = lights, .view = kView, .proj = Projection()});
        },
        true);
  }

  TEST_CASE("DebugDraw and HudRenderer") {
    Rig rig;
    CheckContract(rig, DebugDraw::Create(*rig.device, rig.shaders.Get()),
                  [&](DebugDraw &pass, FrameBuilder &frame) {
                    pass.Clear();
                    pass.AddLine({0.0f, 0.0f, -2.0f}, {1.0f, 0.0f, -2.0f}, glm::vec4{1.0f});
                    return pass.AddToGraph(frame,
                                           {.color_target = Produced(frame, "Color", kColor),
                                            .depth_target = Produced(frame, "Depth", kDepth)});
                  });
    CheckContract(rig, HudRenderer::Create(*rig.device, rig.shaders.Get()),
                  [&](HudRenderer &pass, FrameBuilder &frame) {
                    pass.Clear();
                    pass.DrawRect(1.0f, 1.0f, 8.0f, 8.0f, glm::vec4{1.0f});
                    return pass.AddToGraph(frame, {.target = Produced(frame, "Color", kColor)});
                  });
  }

  TEST_CASE("FrameUniformBuffer is move-only and survives repeated Destroy") {
    Rig rig;
    auto created = FrameUniformBuffer::Create(*rig.device);
    REQUIRE(created.has_value());
    FrameUniformBuffer ubo = std::move(*created);
    CHECK(ubo.IsValid());

    for (u32 i = 0u; i < 2u * FrameUniformBuffer::kFramesInFlight; ++i) {
      rig.Frame([&](FrameBuilder &frame) { CHECK(ubo.Update(frame, FrameUniforms{})); });
    }

    FrameUniformBuffer moved = std::move(ubo);
    CHECK_FALSE(ubo.IsValid());
    CHECK(moved.IsValid());
    rig.Frame(
        [&](FrameBuilder &frame) { CHECK_FALSE(ubo.Update(frame, FrameUniforms{}).has_value()); });
    moved.Destroy();
    moved.Destroy();
    CHECK_FALSE(moved.IsValid());
  }

  TEST_CASE("OnSubmitted runs in order with the frame's timeline point before EndFrame returns") {
    Rig rig;
    std::vector<int> order;
    rhi::TimelinePoint seen{};
    rig.Frame([&](FrameBuilder &frame) {
      frame.OnSubmitted([&](rhi::TimelinePoint point) {
        order.push_back(1);
        seen = point;
      });
      frame.OnSubmitted([&](rhi::TimelinePoint) { order.push_back(2); });
      CHECK(order.empty());
    });
    CHECK(order == std::vector<int>{1, 2});
    CHECK(seen.value == rig.ctx.LastSubmittedPoint().value);

    /* Callbacks belong to one frame. */
    rig.Frame([](FrameBuilder &) {});
    CHECK(order.size() == 2u);
  }

  TEST_CASE("OnSubmitted never runs for failed or skipped frames") {
    Rig rig;
    u32 calls = 0u;
    const auto count = [&](rhi::TimelinePoint) { ++calls; };

    SUBCASE("a pass callback fails") {
      auto frame = rig.ctx.BeginFrame(*rig.device);
      REQUIRE(frame.has_value());
      frame->OnSubmitted(count);
      frame->AddPass("Broken").SideEffect(true).Execute([](RenderPassCtx &) -> VoidResult {
        return std::unexpected(Error{ErrorCategory::DeviceFailure, "broken"});
      });
      CHECK_FALSE(rig.ctx.EndFrame(*rig.device, *frame).has_value());
    }
    SUBCASE("the frame is marked failed") {
      auto frame = rig.ctx.BeginFrame(*rig.device);
      REQUIRE(frame.has_value());
      frame->OnSubmitted(count);
      frame->Fail(Error{ErrorCategory::DeviceFailure, "allocation"});
      const auto ended = rig.ctx.EndFrame(*rig.device, *frame);
      REQUIRE_FALSE(ended.has_value());
      CHECK(ended.error().message == "allocation");
    }
    SUBCASE("the frame is abandoned") {
      auto frame = rig.ctx.BeginFrame(*rig.device);
      REQUIRE(frame.has_value());
      frame->OnSubmitted(count);
    }
    SUBCASE("the frame is skipped while minimised") {
      REQUIRE(rig.ctx.Resize(*rig.device, 0u, 0u));
      auto frame = rig.ctx.BeginFrame(*rig.device);
      REQUIRE(frame.has_value());
      CHECK(frame->IsSkipped());
      frame->OnSubmitted(count);
      CHECK(rig.ctx.EndFrame(*rig.device, *frame).has_value());
    }
    CHECK(calls == 0u);
  }

  TEST_CASE("Failed and skipped frames neither wedge nor early-release ring slots") {
    Rig rig;
    auto ubo = FrameUniformBuffer::Create(*rig.device);
    auto clustered = ClusteredLightingPass::Create(*rig.device, rig.shaders.Get());
    REQUIRE(ubo.has_value());
    REQUIRE(clustered.has_value());

    for (u32 i = 0u; i < 4u * FrameUniformBuffer::kFramesInFlight; ++i) {
      auto frame = rig.ctx.BeginFrame(*rig.device);
      REQUIRE(frame.has_value());
      const auto updated = ubo->Update(*frame, FrameUniforms{});
      REQUIRE_MESSAGE(updated.has_value(), (updated.has_value() ? "" : updated.error().message));
      const GraphHandle grid = clustered->AddToGraph(*frame, {.proj = Projection()});
      Consume(*frame, grid, true);
      if (i % 2u == 0u) {
        frame->Fail(Error{ErrorCategory::DeviceFailure, "dropped"});
        CHECK_FALSE(rig.ctx.EndFrame(*rig.device, *frame).has_value());
      } else {
        CHECK(rig.ctx.EndFrame(*rig.device, *frame).has_value());
      }
    }

    REQUIRE(rig.ctx.Resize(*rig.device, 0u, 0u));
    auto skipped = rig.ctx.BeginFrame(*rig.device);
    REQUIRE(skipped.has_value());
    const u32 slot = ubo->Slot();
    CHECK(ubo->Update(*skipped, FrameUniforms{}).has_value());
    CHECK(ubo->Slot() == slot);
    CHECK_FALSE(clustered->AddToGraph(*skipped, {}).IsValid());
  }

  TEST_CASE("StagingUploader releases its ring region through the frame") {
    Rig rig;
    auto uploader = StagingUploader::Create(*rig.device, 4096u);
    REQUIRE(uploader.has_value());
    rig.Frame([&](FrameBuilder &frame) { uploader->Track(frame); });
  }

  TEST_CASE("Stale mesh and material handles never reach the entry that reused their slot") {
    Rig rig;
    auto ubo = FrameUniformBuffer::Create(*rig.device);
    auto pbr = ForwardPbrPass::Create(*rig.device, rig.shaders.Get());
    REQUIRE(ubo.has_value());
    REQUIRE(pbr.has_value());

    const RenderObject live = rig.scene.Queue().front();
    GpuScene::FrameStats stats{};
    const auto draw = [&] {
      rig.Frame([&](FrameBuilder &frame) {
        REQUIRE(ubo->Update(frame, FrameUniforms{}));
        Consume(frame, pbr->AddToGraph(frame, {.scene = &rig.scene,
                                               .frame_ubo = ubo->Current(),
                                               .color_target = frame.Target("Color", kColor),
                                               .depth_target = frame.Target("Depth", kDepth),
                                               .out_stats = &stats}));
      });
    };

    draw();
    CHECK(stats.draw_calls == 1u);

    /* A stale material handle never resolves to the material that reused its slot; the object is
     * drawn with the default material. */
    REQUIRE(rig.scene.DestroyMaterial(live.material));
    const auto reused = rig.scene.CreateMaterial({});
    REQUIRE(reused.has_value());
    CHECK(reused->index == live.material.index);
    CHECK(rig.scene.GetMaterial(live.material) == nullptr);
    draw();
    CHECK(stats.draw_calls == 1u);

    REQUIRE(rig.scene.DestroyMesh(*rig.device, live.mesh));
    CHECK(rig.scene.GetMesh(live.mesh) == nullptr);
    draw();
    CHECK(stats.draw_calls == 0u);
  }

  TEST_CASE("DynamicVertexRing grows an empty slot from a zero minimum") {
    auto dev_res = rhi::RhiDevice::Create({});
    if (!dev_res) {
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
    }
    auto &device = **dev_res;
    const std::array<std::byte, 64> bytes{};
    DynamicVertexRing<1u> ring;
    const auto buffer = ring.Upload(device, bytes, "ZeroMinimum", 0u);
    REQUIRE(buffer.has_value());
    CHECK(static_cast<bool>(*buffer));
    ring.Shutdown(device);
  }

  TEST_CASE("Upload rings release their buffers when destroyed or assigned over") {
    auto dev_res = rhi::RhiDevice::Create({});
    REQUIRE(dev_res.has_value());
    auto &device = **dev_res;
    const std::array<std::byte, 64> bytes{};
    rhi::BufferHandle vertices;
    rhi::BufferHandle first;
    rhi::BufferHandle second;
    {
      DynamicVertexRing<1u> ring;
      vertices = ring.Upload(device, bytes, "Scoped").value();
      UploadStorageRing<u32, 1u> storage;
      REQUIRE(storage.Create(device, 4u, "First").has_value());
      first = storage.Buffer(0u);
      UploadStorageRing<u32, 1u> other;
      REQUIRE(other.Create(device, 4u, "Second").has_value());
      second = other.Buffer(0u);
      storage = std::move(other);
      CHECK_FALSE(device.Destroy(first).has_value());
    }
    CHECK_FALSE(device.Destroy(vertices).has_value());
    CHECK_FALSE(device.Destroy(second).has_value());
  }

} /* TEST_SUITE("PassContract") */

#endif
