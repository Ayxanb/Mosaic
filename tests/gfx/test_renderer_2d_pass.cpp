#include <doctest.h>

#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/renderer_2d_pass.hpp>
#include <mosaic/gfx_2d/components.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/rhi/rhi_device.hpp>
#include <mosaic/ui/components.hpp>

#include "test_stub_shaders.hpp"

using namespace mosaic;
using namespace mosaic::gfx_2d;
using namespace mosaic::gfx;

TEST_SUITE("Renderer2DPass") {

  TEST_CASE("Renderer2DPassDesc defaults, move semantics, and unmounted Assets error") {
    static_assert(!std::is_copy_constructible_v<Renderer2DPass>);
    static_assert(!std::is_copy_assignable_v<Renderer2DPass>);
    static_assert(std::is_nothrow_move_constructible_v<Renderer2DPass>);
    static_assert(std::is_nothrow_move_assignable_v<Renderer2DPass>);

    const Renderer2DInput desc{};
    CHECK(desc.pass_name == "Renderer2D");
    CHECK(desc.after_pass.empty());
    CHECK(desc.clear_target == true);
    CHECK(desc.scene.default_sampler_slot == 0u);
    CHECK(desc.scene.font_atlas == nullptr);
    CHECK_FALSE(desc.scene.camera.has_value());

    Renderer2DPass pass;
    CHECK_FALSE(pass.IsValid());
    CHECK(pass.LastSubmittedItems() == 0u);

    auto dev_res = rhi::RhiDevice::Create({});
    if (!dev_res) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(dev_res.has_value(),
                      "Null RHI RhiDevice::Create failed: ", dev_res.error().message);
#else
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
#endif
    }
    auto &dev = **dev_res;

    Assets empty_assets;
    CHECK_FALSE(Renderer2DPass::Create(dev, empty_assets).has_value());
    pass.Destroy();
  }

  /* The stub shaders have no body, which real drivers do not survive. */
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  TEST_CASE("Renderer2DPass standalone 2D and UI overlay modes on FrameBuilder") {
    auto dev_res = rhi::RhiDevice::Create({});
    REQUIRE(dev_res.has_value());
    auto &dev = **dev_res;

    RenderContext ctx;
    REQUIRE(ctx.Initialize(dev, {.width = 640u,
                                 .height = 360u,
                                 .vsync = false,
                                 .enable_gpu_profiler = false,
                                 .create_swapchain = false})
                .has_value());

    const test::StubShaders shaders;
    auto pass_res =
        Renderer2DPass::Create(dev, shaders.Get(), {.target_format = rhi::Format::R8G8B8A8_UNORM});
    REQUIRE(pass_res.has_value());
    Renderer2DPass pass2d = std::move(*pass_res);
    CHECK(pass2d.IsValid());

    ecs::World world;
    const ecs::Entity e_sprite = world.Create();
    auto &sprite = world.Add<ecs::SpriteComponent>(e_sprite);
    sprite.size = {64.0f, 64.0f};
    sprite.color = {0.2f, 0.8f, 0.4f, 1.0f};

    const ecs::Entity e_rect = world.Create();
    auto &rect = world.Add<ecs::UIRectComponent>(e_rect);
    rect.offset_px = {20.0f, 20.0f};
    rect.size_px = {160.0f, 40.0f};
    rect.color = {0.1f, 0.2f, 0.3f, 0.9f};

    /* 1. Standalone 2D mode (clear_target = true). */
    {
      auto frame_res = ctx.BeginFrame(dev);
      REQUIRE(frame_res.has_value());
      auto &frame = *frame_res;

      const GraphHandle target = frame.Target("Color2D", rhi::Format::R8G8B8A8_UNORM);
      (void)pass2d.AddToGraph(frame, {
                                         .target = target,
                                         .world = &world,
                                         .pass_name = "Standalone2D",
                                         .clear_target = true,
                                         .clear_color = {0.05f, 0.08f, 0.12f, 1.0f},
                                         .overlay_hook =
                                             [](HudRenderer &hud) {
                                               hud.DrawRect(4.0f, 4.0f, 32.0f, 16.0f,
                                                            {1.0f, 1.0f, 1.0f, 1.0f});
                                             },
                                     });

      REQUIRE(ctx.EndFrame(dev, frame).has_value());
      CHECK(pass2d.LastSubmittedItems() >= 2u);
      CHECK(pass2d.Hud().QuadCount() >= 3u);
    }

    /* 2. UI overlay mode (clear_target = false, ordered after BaseScene). */
    {
      auto frame_res = ctx.BeginFrame(dev);
      REQUIRE(frame_res.has_value());
      auto &frame = *frame_res;

      const GraphHandle target = frame.Target("ColorOverlay", rhi::Format::R8G8B8A8_UNORM);
      std::vector<std::string> exec_order;
      frame.AddPass("BaseScene")
          .Write(target, rhi::ImageLayout::ColorAttachment)
          .Execute([&](RenderPassCtx &) -> VoidResult {
            exec_order.emplace_back("BaseScene");
            return {};
          });

      (void)pass2d.AddToGraph(frame, {
                                         .target = target,
                                         .world = &world,
                                         .pass_name = "UiOverlay",
                                         .after_pass = "BaseScene",
                                         .clear_target = false,
                                         .overlay_hook =
                                             [&](HudRenderer &hud) {
                                               exec_order.emplace_back("UiOverlay");
                                               hud.DrawRectOutline(10.0f, 10.0f, 100.0f, 30.0f,
                                                                   2.0f, {1.0f, 0.9f, 0.2f, 1.0f});
                                             },
                                     });

      REQUIRE(ctx.EndFrame(dev, frame).has_value());
      REQUIRE(exec_order.size() == 2u);
      CHECK(exec_order[0] == "BaseScene");
      CHECK(exec_order[1] == "UiOverlay");
    }

    pass2d.Destroy();
    CHECK_FALSE(pass2d.IsValid());
    ctx.Destroy(dev);
  }
#endif

  /* The stub shaders have no body, which real drivers do not survive. */
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  TEST_CASE("Renderer2DPass fails the frame when the quads cannot be drawn") {
    auto dev_res = rhi::RhiDevice::Create({});
    REQUIRE(dev_res.has_value());
    auto &dev = **dev_res;
    RenderContext ctx;
    REQUIRE(ctx.Initialize(dev, {.width = 64u, .height = 64u, .create_swapchain = false}));
    const test::StubShaders shaders;
    auto created = Renderer2DPass::Create(dev, shaders.Get());
    REQUIRE(created.has_value());
    Renderer2DPass pass = std::move(*created);
    const ecs::World world;

    auto frame = ctx.BeginFrame(dev);
    REQUIRE(frame.has_value());
    const GraphHandle color = frame->Target("Color2D", rhi::Format::R8G8B8A8_UNORM);
    /* Three uploads into the frame's unsubmitted encoder hold every vertex buffer of the ring, so
       the upload of the 2D pass fails. */
    pass.Hud().DrawRect(0.0f, 0.0f, 8.0f, 8.0f, {1.0f, 1.0f, 1.0f, 1.0f});
    for (const std::string_view name : {"Hud0", "Hud1", "Hud2"}) {
      REQUIRE(pass.Hud().AddToGraph(*frame, {.target = color, .pass_name = name}).IsValid());
    }
    (void)pass.AddToGraph(*frame,
                          {.target = color, .world = &world, .overlay_hook = [](HudRenderer &hud) {
                             hud.DrawRect(0.0f, 0.0f, 8.0f, 8.0f, {1.0f, 1.0f, 1.0f, 1.0f});
                           }});
    const auto ended = ctx.EndFrame(dev, *frame);
    REQUIRE_FALSE(ended.has_value());
    INFO(ended.error().message);
    CHECK(ended.error().message.find("Renderer2DPass") != std::string::npos);
    pass.Destroy();
    ctx.Destroy(dev);
  }
#endif

  /* The stub shaders have no body, which real drivers do not survive. */
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
  TEST_CASE("Renderer2DPass move, resize, and repeated Destroy") {
    auto dev_res = rhi::RhiDevice::Create({});
    REQUIRE(dev_res.has_value());
    auto &dev = **dev_res;
    RenderContext ctx;
    REQUIRE(ctx.Initialize(dev, {.width = 64u, .height = 64u, .create_swapchain = false}));
    const test::StubShaders shaders;
    auto created = Renderer2DPass::Create(dev, shaders.Get());
    REQUIRE(created.has_value());
    Renderer2DPass pass = std::move(*created);
    const ecs::World world;

    const auto run = [&](Renderer2DPass &target) {
      auto frame = ctx.BeginFrame(dev);
      REQUIRE(frame.has_value());
      const GraphHandle color = frame->Target("Color2D", rhi::Format::R8G8B8A8_UNORM);
      const bool added = target.AddToGraph(*frame, {.target = color, .world = &world}).IsValid();
      REQUIRE(ctx.EndFrame(dev, *frame));
      return added;
    };

    CHECK(run(pass));
    REQUIRE(ctx.Resize(dev, 128u, 96u));
    CHECK(run(pass));

    Renderer2DPass moved = std::move(pass);
    CHECK_FALSE(pass.IsValid());
    CHECK_FALSE(run(pass));
    CHECK(run(moved));
    moved.Destroy();
    moved.Destroy();
    pass.Destroy();
    CHECK_FALSE(moved.IsValid());
    CHECK_FALSE(run(moved));
    ctx.Destroy(dev);
  }
#endif

} /* TEST_SUITE("Renderer2DPass") */
