/* Minimal compile-tested 2D & UI onboarding example for Mosaic.
   Uses mosaic::gfx_2d exclusively (zero 3D/PBR dependency): RuntimeHost,
   RenderContext, Renderer2DPass, SpriteComponent, UIRectComponent,
   ParticleEmitterComponent, and clickable ButtonComponent. */

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/renderer_2d.hpp>
#include <mosaic/gfx_2d/renderer_2d_pass.hpp>
#include <mosaic/gfx_2d/components.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/ui/layout.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

struct Hello2DState {
  const char *argv0 = nullptr;
  mosaic::Assets assets{};
  mosaic::ecs::World world{};
  std::unique_ptr<mosaic::rhi::RhiDevice> rhi{};
  mosaic::gfx::RenderContext render_ctx{};
  mosaic::gfx_2d::Renderer2DPass pass_2d{};
  mosaic::ecs::Entity sprite = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity emitter = mosaic::ecs::InvalidEntity;
  u32 click_count = 0u;
  f32 elapsed = 0.0f;
  mosaic::gfx::ScreenshotOption screenshot{};

  mosaic::VoidResult OnInit(mosaic::RuntimeHost &host) {
    MOSAIC_TRY(assets.MountEngineDefaults(argv0 != nullptr ? argv0 : ""));

    auto dev_res = mosaic::rhi::RhiDevice::Create(
        {.presentation_window = host.GetWindow(), .app_name = host.Config().title});
    if (!dev_res) {
      return std::unexpected(dev_res.error());
    }
    rhi = std::move(*dev_res);

    MOSAIC_TRY(render_ctx.Initialize(*rhi, {.width = host.FrameState().window_width,
                                            .height = host.FrameState().window_height,
                                            .vsync = true,
                                            .enable_gpu_profiler = false,
                                            .create_swapchain = true}));
    auto pass_res = mosaic::gfx_2d::Renderer2DPass::Create(
        *rhi, assets, {.target_format = render_ctx.SwapchainFormat()});
    if (!pass_res) {
      return std::unexpected(pass_res.error());
    }
    pass_2d = std::move(*pass_res);

    /* Decorative backdrop panel. */
    const auto panel = world.Create();
    auto &p = world.Add<mosaic::ecs::PanelComponent>(panel);
    p.anchor = {0.5f, 0.5f};
    p.pivot = {0.5f, 0.5f};
    p.position = {0.0f, 0.0f};
    p.size_px = {420.0f, 240.0f};
    p.bg_color = {0.10f, 0.13f, 0.19f, 0.94f};
    p.border = 2.0f;
    p.border_color = {0.30f, 0.52f, 0.78f, 1.0f};

    /* Animated colored sprite bar. */
    sprite = world.Create();
    auto &sp = world.Add<mosaic::ecs::SpriteComponent>(sprite);
    sp.size = {48.0f, 48.0f};
    sp.color = {0.25f, 0.80f, 0.55f, 1.0f};
    (void)mosaic::ecs::AddTransform(world, sprite);

    /* Interactive UI button centered inside the panel. */
    const auto button = world.Create();
    auto &btn = world.Add<mosaic::ecs::ButtonComponent>(button);
    btn.anchor = {0.5f, 0.5f};
    btn.pivot = {0.5f, 0.5f};
    btn.position = {0.0f, 36.0f};
    btn.size_px = {200.0f, 44.0f};
    btn.font_size = 20.0f;
    btn.text = "CLICK ME";
    btn.normal_color = {0.20f, 0.48f, 0.82f, 1.0f};
    btn.hover_color = {0.28f, 0.60f, 0.95f, 1.0f};
    btn.press_color = {0.14f, 0.34f, 0.60f, 1.0f};
    btn.layer = 2;

    /* Simple screen-space particle emitter for visual motion. */
    emitter = world.Create();
    (void)mosaic::ecs::AddTransform(world, emitter);
    auto &pe = world.Add<mosaic::ecs::ParticleEmitterComponent>(emitter);
    pe.world_space = false;
    pe.spawn_rate = 18.0f;
    pe.lifetime = 1.4f;
    pe.velocity = {0.0f, -45.0f, 0.0f};
    pe.velocity_spread = 35.0f;
    pe.gravity = {0.0f, 20.0f, 0.0f};
    pe.color = {0.95f, 0.68f, 0.25f};

    return {};
  }

  void OnUpdate(mosaic::RuntimeHost &host, const mosaic::RuntimeFrameState &frame) {
    if (mosaic::input::IsKeyPressed(mosaic::input::Keys::Escape)) {
      host.RequestExit(0);
      return;
    }

    const f32 dt = static_cast<f32>(frame.frame_dt);
    elapsed += dt;

    /* Cycle the sprite hue lightly over time. */
    auto &sp = world.Get<mosaic::ecs::SpriteComponent>(sprite);
    sp.color = {
        0.35f + 0.25f * std::sin(elapsed * 2.0f),
        0.65f + 0.25f * std::sin(elapsed * 2.0f + 2.1f),
        0.75f + 0.20f * std::sin(elapsed * 2.0f + 4.2f),
        1.0f,
    };

    i32 mx = 0;
    i32 my = 0;
    mosaic::input::GetMousePosition(&mx, &my);
    const bool mouse_down = mosaic::input::IsButtonDown(mosaic::input::Buttons::Left);
    const glm::vec2 viewport{static_cast<f32>(frame.window_width),
                             static_cast<f32>(frame.window_height)};
    const auto ui_res = mosaic::ui::UpdateUILayoutAndButtons(
        world, viewport, {static_cast<f32>(mx), static_cast<f32>(my)}, mouse_down);
    click_count += ui_res.clicked_count;

    mosaic::gfx_2d::StepParticles2D(world, dt);

    /* Keep the sprite inside the panel above the button, and the emitter on its top edge. */
    const glm::vec2 centre = 0.5f * viewport;
    world.Get<mosaic::ecs::TransformComponent>(sprite).position = {centre.x - 24.0f,
                                                                   centre.y - 76.0f, 0.0f};
    world.Get<mosaic::ecs::TransformComponent>(emitter).position = {centre.x, centre.y - 120.0f,
                                                                    0.0f};
  }

  void OnResize(mosaic::RuntimeHost &, u32 width, u32 height) {
    if (rhi && render_ctx.IsReady() && width > 0u && height > 0u) {
      (void)render_ctx.Resize(*rhi, width, height);
    }
  }

  void OnRender(mosaic::RuntimeHost &host, const mosaic::RuntimeFrameState &frame) {
    if (!rhi || !render_ctx.IsReady()) {
      return;
    }

    auto frame_res = render_ctx.BeginFrame(*rhi);
    if (!frame_res) {
      host.RequestExit(1);
      return;
    }

    auto &fg = *frame_res;
    if (!fg.IsSkipped()) {
      const auto target = fg.ImportSwapchain();
      const std::string status = "Clicks: " + std::to_string(click_count) + " | ESC: exit";
      (void)pass_2d.AddToGraph(fg, {
                                       .target = target,
                                       .world = &world,
                                       .pass_name = "Hello2D",
                                       .clear_target = true,
                                       .clear_color = {0.06f, 0.08f, 0.12f, 1.0f},
                                       .overlay_hook =
                                           [&status](mosaic::gfx::HudRenderer &hud) {
                                             hud.DrawText(24.0f, 24.0f, 2.0f, "MOSAIC HELLO 2D",
                                                          {0.95f, 0.98f, 1.0f, 1.0f});
                                             hud.DrawText(24.0f, 52.0f, 1.25f, status,
                                                          {0.72f, 0.86f, 0.98f, 1.0f});
                                           },
                                   });
      screenshot.AddToGraph(*rhi, fg, target, frame.frame_index);

      if (auto er = render_ctx.EndFrame(*rhi, fg); !er) {
        std::fprintf(stderr, "RenderContext::EndFrame failed: %s\n", er.error().message.c_str());
        host.RequestExit(1);
      }
    }
  }

  void OnShutdown(mosaic::RuntimeHost &host) {
    if (!rhi) {
      return;
    }
    render_ctx.WaitIdle(*rhi);
    (void)rhi->CollectGarbage();
    if (auto shot = screenshot.Finish(); !shot) {
      std::fprintf(stderr, "Screenshot failed: %s\n", shot.error().message.c_str());
      host.RequestExit(1);
    }
    pass_2d.Destroy();
    render_ctx.Destroy(*rhi);
    rhi.reset();
  }
};

} /* namespace */

int main(int argc, char **argv) {
  mosaic::RuntimeHostConfig cfg{};
  cfg.title = "Mosaic - Hello 2D";
  cfg.width = 960u;
  cfg.height = 600u;
  cfg.resizable = true;

  Hello2DState state{};
  state.argv0 = (argc > 0) ? argv[0] : nullptr;
  if (auto r = state.screenshot.ParseArgs(argc, argv); !r) {
    std::fprintf(stderr, "%s\n", r.error().message.c_str());
    return 1;
  }
  cfg.fixed_frame_time = state.screenshot.Requested();

  mosaic::RuntimeHostCallbacks callbacks{};
  callbacks.on_init = [&state](mosaic::RuntimeHost &host) { return state.OnInit(host); };
  callbacks.on_update = [&state](mosaic::RuntimeHost &host,
                                 const mosaic::RuntimeFrameState &frame) {
    state.OnUpdate(host, frame);
  };
  callbacks.on_resize = [&state](mosaic::RuntimeHost &host, u32 w, u32 h) {
    state.OnResize(host, w, h);
  };
  callbacks.on_render = [&state](mosaic::RuntimeHost &host,
                                 const mosaic::RuntimeFrameState &frame) {
    state.OnRender(host, frame);
  };
  callbacks.on_shutdown = [&state](mosaic::RuntimeHost &host) { state.OnShutdown(host); };

  mosaic::RuntimeHost host;
  if (auto res = host.Run(cfg, std::move(callbacks), argc, argv); !res) {
    std::fprintf(stderr, "RuntimeHost::Run failed: %s\n", res.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}
