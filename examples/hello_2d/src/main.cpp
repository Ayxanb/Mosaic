/* Minimal compile-tested 2D & UI onboarding example for Mosaic.
   Uses mosaic::gfx_2d exclusively (zero 3D/PBR dependency): a tilemap seen through a Camera2D,
   sprites, particles, and a panel of retained widgets styled by a JSON sheet from the sample's
   content pack. */

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/renderer_2d.hpp>
#include <mosaic/gfx_2d/renderer_2d_pass.hpp>
#include <mosaic/gfx_2d/components.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/ui/layout.hpp>
#include <mosaic/ui/style_sheet.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

struct Hello2DState {
  const char *argv0 = nullptr;
  mosaic::Assets assets{};
  mosaic::ecs::World world{};
  std::unique_ptr<mosaic::rhi::RhiDevice> rhi{};
  mosaic::gfx::RenderContext render_ctx{};
  mosaic::gfx_2d::Renderer2DPass pass_2d{};
  mosaic::gfx::GpuTexture2D tileset{};
  mosaic::gfx_2d::Camera2D camera{.center = {640.0f, 400.0f}};
  mosaic::ecs::Entity sprite = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity emitter = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity particles_box = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity zoom_slider = mosaic::ecs::InvalidEntity;
  u32 click_count = 0u;
  f32 elapsed = 0.0f;
  mosaic::gfx::ScreenshotOption screenshot{};

  /* A tileset of two 16x16 tiles, light and dark, made here instead of loaded from a file. */
  mosaic::VoidResult UploadTileset() {
    constexpr u32 kTile = 16u;
    std::vector<u8> pixels;
    for (u32 y = 0u; y < kTile; ++y) {
      for (u32 x = 0u; x < 2u * kTile; ++x) {
        const bool edge = x % kTile == 0u || y == 0u;
        const u8 shade = static_cast<u8>((x < kTile ? 52u : 66u) + (edge ? 20u : 0u));
        pixels.insert(pixels.end(),
                      {shade, static_cast<u8>(shade + 6u), static_cast<u8>(shade + 18u), u8{255u}});
      }
    }
    MOSAIC_TRY_ASSIGN(auto uploader, mosaic::gfx::StagingUploader::Create(*rhi));
    MOSAIC_TRY_ASSIGN(auto commands, rhi->BeginCommands(mosaic::rhi::QueueType::Graphics));
    MOSAIC_TRY_ASSIGN(
        tileset, mosaic::gfx::UploadTexture2D(*rhi, uploader, commands, 2u * kTile, kTile, pixels));
    MOSAIC_TRY_ASSIGN(const auto uploaded, uploader.Submit(*rhi, std::move(commands)));
    MOSAIC_TRY(rhi->Wait(uploaded));
    return {};
  }

  mosaic::VoidResult OnInit(mosaic::RuntimeHost &host) {
    MOSAIC_TRY(assets.MountEngineDefaults(argv0 != nullptr ? argv0 : ""));
    const std::string exe = mosaic::platform::GetExecutablePath();
    MOSAIC_TRY(assets.MountPack(exe.substr(0u, exe.find_last_of("/\\") + 1u) + "content/hello_2d"));

    MOSAIC_TRY_ASSIGN(rhi, mosaic::rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                                           .app_name = host.Config().title}));
    MOSAIC_TRY(
        render_ctx.Initialize(*rhi, {.width = host.FrameState().window_width,
                                     .height = host.FrameState().window_height,
                                     .vsync = true,
                                     .enable_gpu_profiler = false,
                                     .create_swapchain = true,
                                     .frame_graph = {.dump_graphs = host.GetApp().DumpGraphs()}}));
    MOSAIC_TRY_ASSIGN(pass_2d, mosaic::gfx_2d::Renderer2DPass::Create(
                                   *rhi, assets, {.target_format = render_ctx.SwapchainFormat()}));
    MOSAIC_TRY(UploadTileset());

    /* A 40x25 checkerboard in world space, behind everything. */
    const auto map = world.Create();
    auto &tiles = world.Add<mosaic::ecs::TilemapComponent>(map);
    tiles.tile_size_px = {32.0f, 32.0f};
    tiles.grid_w = 40;
    tiles.grid_h = 25;
    tiles.columns = 2;
    tiles.tex_slot = mosaic::rhi::BindlessSlot{static_cast<i32>(tileset.bindless_slot)};
    tiles.layer = -1;
    for (i32 i = 0; i < tiles.grid_w * tiles.grid_h; ++i) {
      tiles.tiles.push_back((i % tiles.grid_w + i / tiles.grid_w) % 2);
    }

    /* Backdrop panel in the middle of the window. */
    const auto panel = world.Create();
    auto &p = world.Add<mosaic::ecs::PanelComponent>(panel);
    p.anchor = {0.5f, 0.5f};
    p.pivot = {0.5f, 0.5f};
    p.style_class = "panel";

    /* Animated colored sprite. */
    sprite = world.Create();
    auto &sp = world.Add<mosaic::ecs::SpriteComponent>(sprite);
    sp.size = {48.0f, 48.0f};
    sp.color = {0.25f, 0.80f, 0.55f, 1.0f};
    sp.layer = 1;
    (void)mosaic::ecs::AddTransform(world, sprite);

    /* Widgets on the panel. Tab moves the keyboard focus between them. */
    const auto button = world.Create();
    auto &btn = world.Add<mosaic::ecs::ButtonComponent>(button);
    btn.anchor = {0.5f, 0.5f};
    btn.pivot = {0.5f, 0.5f};
    btn.position = {0.0f, 0.0f};
    btn.text = "CLICK ME";
    btn.style_class = "button";
    btn.layer = 2;

    particles_box = world.Create();
    auto &box = world.Add<mosaic::ecs::UICheckboxComponent>(particles_box);
    box.label = "Particles";
    box.checked = true;
    box.anchor = {0.5f, 0.5f};
    box.pivot = {0.5f, 0.5f};
    box.position = {0.0f, 52.0f};
    box.style_class = "checkbox";
    box.layer = 2;

    zoom_slider = world.Create();
    auto &zoom = world.Add<mosaic::ecs::UISliderComponent>(zoom_slider);
    zoom.min_value = 0.5f;
    zoom.max_value = 2.0f;
    zoom.value = camera.zoom;
    zoom.anchor = {0.5f, 0.5f};
    zoom.pivot = {0.5f, 0.5f};
    zoom.position = {0.0f, 92.0f};
    zoom.style_class = "slider";
    zoom.layer = 2;

    for (const auto widget : {button, particles_box, zoom_slider}) {
      world.Add<mosaic::ecs::UIFocusableComponent>(widget);
    }

    /* Colors and sizes come from content/hello_2d/ui/style.json. */
    mosaic::ui::UIStyleSheet style;
    MOSAIC_TRY_ASSIGN(const std::string style_json, assets.ReadText("ui/style.json"));
    MOSAIC_TRY(style.LoadJson(style_json));
    (void)style.ApplyToWorld(world);

    /* A fountain in world space, so the camera moves and zooms it with the tiles. */
    emitter = world.Create();
    mosaic::ecs::AddTransform(world, emitter).position = {900.0f, 400.0f, 0.0f};
    auto &pe = world.Add<mosaic::ecs::ParticleEmitterComponent>(emitter);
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
    const glm::vec2 viewport{static_cast<f32>(frame.window_width),
                             static_cast<f32>(frame.window_height)};
    const mosaic::ui::UIFrameResult ui = mosaic::ui::StepUI(
        world, {.viewport_px = viewport,
                .mouse_px = {static_cast<f32>(mx), static_cast<f32>(my)},
                .mouse_down = mosaic::input::IsButtonDown(mosaic::input::Buttons::Left),
                .shift_held = mosaic::input::IsKeyDown(mosaic::input::Keys::Shift),
                .key_events = mosaic::input::DrainRawKeyEvents()});
    click_count += ui.clicked_count;
    camera.zoom = world.Get<mosaic::ecs::UISliderComponent>(zoom_slider).value;
    world.Get<mosaic::ecs::ParticleEmitterComponent>(emitter).playing =
        world.Get<mosaic::ecs::UICheckboxComponent>(particles_box).checked;

    mosaic::gfx_2d::StepParticles2D(world, dt);

    /* Keep the sprite inside the panel, above the button. */
    world.Get<mosaic::ecs::TransformComponent>(sprite).position = {0.5f * viewport.x - 24.0f,
                                                                   0.5f * viewport.y - 96.0f, 0.0f};
  }

  mosaic::VoidResult OnResize(mosaic::RuntimeHost &, u32 width, u32 height) {
    return render_ctx.Resize(*rhi, width, height);
  }

  mosaic::VoidResult OnRender(mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &frame) {
    const std::string status = "Clicks: " + std::to_string(click_count) + " | ESC: exit";
    return render_ctx.RenderFrame(*rhi, [&](mosaic::gfx::FrameBuilder &fg) -> mosaic::VoidResult {
      const auto target = fg.ImportSwapchain();
      (void)pass_2d.AddToGraph(fg, {
                                       .target = target,
                                       .world = &world,
                                       .pass_name = "Hello2D",
                                       .clear_target = true,
                                       .clear_color = {0.06f, 0.08f, 0.12f, 1.0f},
                                       .scene = {.camera = camera},
                                       .overlay_hook =
                                           [&status](mosaic::gfx::HudRenderer &hud) {
                                             hud.DrawText(24.0f, 24.0f, 2.0f, "MOSAIC HELLO 2D",
                                                          {0.95f, 0.98f, 1.0f, 1.0f});
                                             hud.DrawText(24.0f, 52.0f, 1.25f, status,
                                                          {0.72f, 0.86f, 0.98f, 1.0f});
                                           },
                                   });
      screenshot.AddToGraph(*rhi, fg, target, frame.frame_index);
      return {};
    });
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
    mosaic::gfx::DestroyTexture2D(*rhi, tileset);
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

  mosaic::RuntimeHost host;
  if (auto run = host.Run(cfg, mosaic::BindCallbacks(state), argc, argv); !run) {
    std::fprintf(stderr, "%s\n", run.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}
