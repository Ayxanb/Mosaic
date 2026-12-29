// A small complete game: move the cube onto every coin. It has a window, input actions for keyboard
// and gamepad, ECS entities, 3D rendering, a HUD and settings that a mod can patch.
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/input/actions.hpp>
#include <mosaic/platform/gamepad.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/platform/window.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;

constexpr f32 kArenaHalfSize = 9.0f;
constexpr f32 kPickupDistance = 0.9f;

struct Game {
  Assets assets;
  ecs::EcsRuntime ecs;
  input::ActionMap actions;
  std::unique_ptr<rhi::RhiDevice> device;
  gfx::RenderContext render;
  gfx_3d::GpuScene scene;
  gfx_3d::Forward3DPipeline pipeline;
  std::vector<gfx_3d::GpuLight> lights;
  gfx::ScreenshotOption screenshot;

  u32 move_x = 0u;
  u32 move_z = 0u;
  u32 restart = 0u;
  u32 fullscreen = 0u;
  u32 quit = 0u;

  f32 move_speed = 6.0f;
  bool vsync = true;
  ecs::Entity player = ecs::InvalidEntity;
  std::vector<ecs::Entity> coins;
  std::size_t collected = 0u;

  // Files of content/game, patched by every pack mounted above it.
  VoidResult LoadSettings(std::size_t &coin_count) {
    const std::string exe = platform::GetExecutablePath();
    MOSAIC_TRY(assets.MountEngineDefaults(exe));
    MOSAIC_TRY(assets.MountPack(exe.substr(0u, exe.find_last_of("/\\") + 1u) + "content/game"));
    MOSAIC_TRY_ASSIGN(const auto settings, assets.ResolvePatchedJson("config/game.json"));
    if (const auto speed = settings.value.Find("move_speed")) {
      MOSAIC_TRY_ASSIGN(const f64 value, speed->AsF64());
      move_speed = static_cast<f32>(value);
    }
    if (const auto wait = settings.value.Find("vsync")) {
      MOSAIC_TRY_ASSIGN(vsync, wait->AsBool());
    }
    if (const auto count = settings.value.Find("coins")) {
      MOSAIC_TRY_ASSIGN(coin_count, count->AsU64());
    }
    return {};
  }

  void BindInput() {
    using input::Keys;
    move_x = actions.RegisterAxis("MoveX");
    actions.BindAxisKeys(move_x, Keys::D, Keys::A);
    actions.BindGamepadAxis(move_x, input::GamepadAxis::LeftX);
    move_z = actions.RegisterAxis("MoveZ");
    actions.BindAxisKeys(move_z, Keys::S, Keys::W);
    actions.BindGamepadAxis(move_z, input::GamepadAxis::LeftY);
    restart = actions.RegisterAction("Restart");
    actions.BindKey(restart, Keys::R);
    actions.BindGamepadButton(restart, input::GamepadButton::A);
    fullscreen = actions.RegisterAction("Fullscreen");
    actions.BindKey(fullscreen, Keys::F11);
    quit = actions.RegisterAction("Quit");
    actions.BindKey(quit, Keys::Escape);
  }

  ecs::Entity Spawn(glm::vec3 position, gfx_3d::MeshHandle mesh, gfx_3d::MaterialHandle material) {
    ecs::World &world = ecs.GetWorld();
    const ecs::Entity entity = world.Create();
    ecs::AddTransform(world, entity).position = position;
    world.Add<ecs::RenderMeshRefComponent>(entity, {.mesh = mesh, .material = material});
    return entity;
  }

  VoidResult BuildLevel(std::size_t coin_count) {
    MOSAIC_TRY_ASSIGN(const auto box, scene.UploadMesh(*device, assets::MakeBoxMesh(1, 1, 1)));
    MOSAIC_TRY_ASSIGN(const auto coin,
                      scene.UploadMesh(*device, assets::MakeBoxMesh(.5f, .5f, .5f)));
    MOSAIC_TRY_ASSIGN(const auto plane,
                      scene.UploadMesh(*device, assets::MakePlaneMesh(20.0f, 20.0f, 1u, 1u)));
    MOSAIC_TRY_ASSIGN(const auto blue, scene.CreateMaterial({.base_color = {0.2f, 0.6f, 1, 1}}));
    MOSAIC_TRY_ASSIGN(const auto gold, scene.CreateMaterial({.base_color = {1, 0.6f, 0.05f, 1}}));
    MOSAIC_TRY_ASSIGN(const auto gray,
                      scene.CreateMaterial({.base_color = {0.3f, 0.34f, 0.4f, 1}}));

    ecs::World &world = ecs.GetWorld();
    Spawn({0, 0, 0}, plane, gray);
    player = Spawn({0, 0.5f, 0}, box, blue);
    for (std::size_t i = 0u; i < coin_count; ++i) {
      const f32 angle =
          2.0f * std::numbers::pi_v<f32> * static_cast<f32>(i) / static_cast<f32>(coin_count);
      const f32 radius = (i % 2u == 0u) ? 4.0f : 7.0f;
      coins.push_back(
          Spawn({std::cos(angle) * radius, 0.5f, std::sin(angle) * radius}, coin, gold));
    }

    auto &camera = world.Add<ecs::CameraComponent>(world.Create());
    camera.position = {0, 13, 12};
    camera.pitch = glm::radians(-48.0f);
    const ecs::Entity sun = world.Create();
    ecs::AddTransform(world, sun).rotation =
        glm::quat(glm::vec3(glm::radians(-50.0f), glm::radians(35.0f), 0.0f));
    world.Add<ecs::LightComponent>(sun, {.type = rhi::LightType::DIRECTIONAL, .intensity = 3.0f});
    return {};
  }

  VoidResult OnInit(RuntimeHost &host) {
    std::size_t coin_count = 8u;
    MOSAIC_TRY(LoadSettings(coin_count));
    BindInput();
    MOSAIC_TRY_ASSIGN(device, rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                                      .app_name = host.Config().title}));
    MOSAIC_TRY(render.Initialize(*device, {.width = host.FrameState().window_width,
                                           .height = host.FrameState().window_height,
                                           .vsync = vsync}));
    MOSAIC_TRY_ASSIGN(pipeline, gfx_3d::Forward3DPipeline::Create(*device, assets));
    return BuildLevel(coin_count);
  }

  void OnUpdate(RuntimeHost &host, const RuntimeFrameState &frame) {
    const f32 dt = static_cast<f32>(frame.frame_dt);
    input::UpdateGamepads();
    actions.UpdateActions(dt);
    if (actions.ActionPressed(quit)) {
      host.RequestExit();
    }
    if (actions.ActionPressed(fullscreen)) {
      const window::WindowHandle shown = host.GetWindow();
      window::SetFullscreen(shown, !window::IsFullscreen(shown));
    }

    ecs::World &world = ecs.GetWorld();
    auto &transform = world.Get<ecs::TransformComponent>(player);
    if (actions.ActionPressed(restart)) {
      transform.position = {0, 0.5f, 0};
      collected = 0u;
      for (const ecs::Entity coin : coins) {
        SetCoinHeight(coin, 0.5f);
      }
    }
    glm::vec3 move(actions.AxisValue(move_x), 0.0f, actions.AxisValue(move_z));
    if (glm::length(move) > 1.0f) {
      move = glm::normalize(move);
    }
    transform.position = glm::clamp(transform.position + move * move_speed * dt,
                                    glm::vec3(-kArenaHalfSize), glm::vec3(kArenaHalfSize));
    transform.dirty = true;

    for (const ecs::Entity coin : coins) {
      const glm::vec3 at = world.Get<ecs::TransformComponent>(coin).position;
      if (at.y > 0.0f && glm::distance(at, transform.position) < kPickupDistance) {
        SetCoinHeight(coin, -5.0f);
        ++collected;
      }
    }
    mosaic::world::UpdateTransforms(world, frame.frame_index, true);
  }

  // A collected coin waits below the floor for a restart.
  void SetCoinHeight(ecs::Entity coin, f32 height) {
    auto &transform = ecs.GetWorld().Get<ecs::TransformComponent>(coin);
    transform.position.y = height;
    transform.dirty = true;
  }

  VoidResult OnResize(RuntimeHost &, u32 width, u32 height) {
    return render.Resize(*device, width, height);
  }

  VoidResult OnRender(RuntimeHost &, const RuntimeFrameState &state) {
    return render.RenderFrame(*device, [&](gfx::FrameBuilder &frame) -> VoidResult {
      const f32 aspect = static_cast<f32>(frame.Width()) / static_cast<f32>(frame.Height());
      gfx_3d::EcsFrameInputs view;
      gfx_3d::EcsRenderSync::SyncFrame(ecs.GetWorld(), scene, lights, aspect, view);

      gfx::HudRenderer &hud = pipeline.Hud();
      hud.Clear();
      const std::string score =
          collected == coins.size()
              ? "All coins collected! R: play again"
              : "Coins " + std::to_string(collected) + " / " + std::to_string(coins.size());
      hud.DrawText(24.0f, 24.0f, 2.0f, score, {1, 1, 1, 1});
      MOSAIC_TRY(pipeline.AddToGraph(
          frame, {.scene = &scene, .camera = view.camera, .sun = view.sun, .lights = lights}));
      screenshot.AddToGraph(*device, frame, frame.ImportSwapchain(), state.frame_index);
      return {};
    });
  }

  void OnShutdown(RuntimeHost &host) {
    if (!device) {
      return;
    }
    render.WaitIdle(*device);
    if (auto saved = screenshot.Finish(); !saved) {
      std::fprintf(stderr, "%s\n", saved.error().message.c_str());
      host.RequestExit(1);
    }
    pipeline.Destroy();
    scene.DestroyAll(*device);
    render.Destroy(*device);
    device.reset();
  }
};

} // namespace

int main(int argc, char **argv) {
  Game game;
  RuntimeHost host;
  RuntimeHostConfig config;
  config.title = "Mosaic Game";
  config.resizable = true;
  if (auto parsed = game.screenshot.ParseArgs(argc, argv); !parsed) {
    std::fprintf(stderr, "%s\n", parsed.error().message.c_str());
    return 1;
  }
  config.fixed_frame_time = game.screenshot.Requested();
  if (auto run = host.Run(config, BindCallbacks(game), argc, argv); !run) {
    std::fprintf(stderr, "%s\n", run.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}
