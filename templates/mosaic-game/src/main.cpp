// A small complete game: move the cube onto every coin. It has a window, input actions for keyboard
// and gamepad, 3D rendering, content that a mod can patch, and a pause menu with display, language
// and key settings that are kept for each player. gameplay.cpp has the rules, as ECS systems and
// physics.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/assets/text_table.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/core/json_reflect.hpp>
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
#include <mosaic/modules/module.hpp>
#include <mosaic/physics/module.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/gamepad.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/platform/window.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "game_ui.hpp"
#include "gameplay.hpp"

// What the player chose in the menu, kept in settings.json.
struct PlayerSettings {
  bool fullscreen = false;
  bool vsync = true;
  std::string language = "en";
};
MOSAIC_REFLECT_COMPONENT(PlayerSettings, fullscreen, vsync, language)

namespace {

using namespace mosaic;

constexpr f32 kArenaHalfSize = 9.0f;
constexpr glm::vec3 kPlayerStart{0.0f, 0.5f, 0.0f};
constexpr const char *kTitle = "Mosaic Game";

MOSAIC_LOG_CATEGORY(LogGame, "Game", ::mosaic::logging::Priority::Info);

// The keys that the menu can change, in the order of MenuItem::Left to MenuItem::Restart.
using GameKeys = std::array<input::Keys, 5u>;

// Everything that lives on the GPU. Members are destroyed from the last to the first, so the device
// goes last; nothing else has to know the order.
struct Graphics {
  std::unique_ptr<rhi::RhiDevice> device;
  gfx::RenderContext render;
  gfx_3d::GpuScene scene;
  gfx_3d::Forward3DPipeline pipeline;
  GameUi ui;
  gfx_3d::MeshHandle coin_mesh;
  gfx_3d::MaterialHandle coin_material;

  ~Graphics() {
    if (device) {
      render.WaitIdle(*device);
    }
  }
};

struct Game {
  Assets assets;
  ecs::EcsRuntime ecs;
  ModuleManager modules;
  input::ActionMap actions;
  std::unique_ptr<Graphics> graphics;
  std::vector<gfx_3d::GpuLight> lights;
  gfx::ScreenshotOption screenshot;

  u32 move_x = 0u;
  u32 move_z = 0u;
  u32 restart = 0u;
  u32 fullscreen = 0u;
  u32 menu = 0u;
  u32 menu_context = 0u;
  std::array<u32, 5u> navigation{};  // In the order of ui::UINavigation::Up to Activate.
  std::optional<MenuItem> listening; // The row that waits for a new key.

  assets::TextTable texts;
  PlayerSettings settings;
  std::vector<std::string> languages;
  std::string player_dir;

  f32 move_speed = 6.0f;
  ecs::Entity player = ecs::InvalidEntity;
  std::size_t coin_count = 8u;
  Score score;
  std::size_t shown_score = 0u;

  // Files of content/game, patched by every pack mounted above it.
  VoidResult LoadContent() {
    const std::string exe = platform::GetExecutablePath();
    MOSAIC_TRY(assets.MountEngineDefaults(exe));
    MOSAIC_TRY(assets.MountPack(exe.substr(0u, exe.find_last_of("/\\") + 1u) + "content/game"));
    MOSAIC_TRY_ASSIGN(const auto config, assets.ResolvePatchedJson("config/game.json"));
    if (const auto speed = config.value.Find("move_speed")) {
      MOSAIC_TRY_ASSIGN(const f64 value, speed->AsF64());
      move_speed = static_cast<f32>(value);
    }
    if (const auto count = config.value.Find("coins")) {
      MOSAIC_TRY_ASSIGN(coin_count, count->AsU64());
    }
    if (const auto listed = config.value.Find("languages")) {
      for (u64 i = 0u; i < listed->Size(); ++i) {
        MOSAIC_TRY_ASSIGN(const std::string_view language, listed->At(i).AsString());
        languages.emplace_back(language);
      }
    }
    if (languages.empty()) {
      languages.emplace_back("en");
    }
    return {};
  }

  // A missing file means that nothing was changed yet; a broken one must not stop the game.
  void LoadPlayerFiles() {
    player_dir = platform::fs::UserDataDir(kTitle);
    const auto report = [](const VoidResult &loaded) {
      if (!loaded && loaded.error().category != ErrorCategory::FileNotFound) {
        MOSAIC_LOG_WARN(LogGame, "{}", loaded.error().message);
      }
    };
    report(core::LoadJson(settings, player_dir + "/settings.json"));
    report(actions.LoadBindings(player_dir + "/keys.json"));
  }

  void SavePlayerFiles() {
    const auto save = [&]() -> VoidResult {
      MOSAIC_TRY(platform::fs::CreateDirectories(player_dir));
      MOSAIC_TRY(core::SaveJson(settings, player_dir + "/settings.json"));
      return actions.SaveBindings(player_dir + "/keys.json");
    };
    if (auto saved = save(); !saved) {
      MOSAIC_LOG_WARN(LogGame, "{}", saved.error().message);
    }
  }

  VoidResult LoadLanguage() {
    if (auto chosen = assets::TextTable::Load(assets, settings.language)) {
      texts = std::move(*chosen);
      return {};
    }
    settings.language = "en"; // The chosen one came with a mod that is gone.
    MOSAIC_TRY_ASSIGN(texts, assets::TextTable::Load(assets, settings.language));
    return {};
  }

  // Actions of the game context do nothing while the menu context is active.
  void BindInput() {
    using input::GamepadButton;
    using input::Keys;
    const u32 game = actions.RegisterContext("Game");
    move_x = actions.RegisterAxis("MoveX", game);
    actions.BindAxisKeys(move_x, Keys::D, Keys::A);
    actions.BindGamepadAxis(move_x, input::GamepadAxis::LeftX);
    move_z = actions.RegisterAxis("MoveZ", game);
    actions.BindAxisKeys(move_z, Keys::S, Keys::W);
    actions.BindGamepadAxis(move_z, input::GamepadAxis::LeftY, -1.0f); // Up on the stick is +1.
    restart = actions.RegisterAction("Restart", game);
    actions.BindKey(restart, Keys::R);
    actions.BindGamepadButton(restart, GamepadButton::A);

    menu = actions.RegisterAction("Menu");
    actions.BindKey(menu, Keys::Escape);
    actions.BindGamepadButton(menu, GamepadButton::Start);
    fullscreen = actions.RegisterAction("Fullscreen");
    actions.BindKey(fullscreen, Keys::F11);

    menu_context = actions.RegisterContext("Menu");
    constexpr std::array kNames{"MenuUp", "MenuDown", "MenuLeft", "MenuRight", "MenuAccept"};
    constexpr std::array kButtons{GamepadButton::DpadUp, GamepadButton::DpadDown,
                                  GamepadButton::DpadLeft, GamepadButton::DpadRight,
                                  GamepadButton::A};
    for (std::size_t i = 0u; i < navigation.size(); ++i) {
      navigation[i] = actions.RegisterAction(kNames[i], menu_context);
      actions.BindGamepadButton(navigation[i], kButtons[i]);
    }
    actions.SetActiveContext(game);
  }

  [[nodiscard]] GameKeys ReadKeys() {
    const auto axes = actions.ListAxes();
    return {axes[move_x].negative_key, axes[move_x].positive_key, axes[move_z].negative_key,
            axes[move_z].positive_key, actions.ListActions()[restart].primary_key};
  }

  // A key that is already in use changes places with the old one.
  void ChangeKey(MenuItem item, input::Keys key) {
    GameKeys keys = ReadKeys();
    input::Keys &changed =
        keys[static_cast<std::size_t>(item) - static_cast<std::size_t>(MenuItem::Left)];
    std::ranges::replace(keys, key, changed);
    changed = key;
    actions.SetPrimaryAxisKeyBinding(move_x, keys[1], keys[0]);
    actions.SetPrimaryAxisKeyBinding(move_z, keys[3], keys[2]);
    actions.SetPrimaryKeyBinding(restart, keys[4]);
  }

  ecs::Entity Spawn(glm::vec3 position, gfx_3d::MeshHandle mesh, gfx_3d::MaterialHandle material) {
    ecs::World &world = ecs.GetWorld();
    const ecs::Entity entity = world.Create();
    ecs::AddTransform(world, entity).position = position;
    world.Add<ecs::RenderMeshRefComponent>(entity, {.mesh = mesh, .material = material});
    return entity;
  }

  VoidResult BuildLevel() {
    rhi::RhiDevice &device = *graphics->device;
    gfx_3d::GpuScene &scene = graphics->scene;
    MOSAIC_TRY_ASSIGN(const auto box, scene.UploadMesh(device, assets::MakeBoxMesh(1, 1, 1)));
    MOSAIC_TRY_ASSIGN(graphics->coin_mesh,
                      scene.UploadMesh(device, assets::MakeBoxMesh(.5f, .5f, .5f)));
    MOSAIC_TRY_ASSIGN(const auto plane,
                      scene.UploadMesh(device, assets::MakePlaneMesh(20.0f, 20.0f, 1u, 1u)));
    MOSAIC_TRY_ASSIGN(const auto blue, scene.CreateMaterial({.base_color = {0.2f, 0.6f, 1, 1}}));
    MOSAIC_TRY_ASSIGN(graphics->coin_material,
                      scene.CreateMaterial({.base_color = {1, 0.6f, 0.05f, 1}}));
    MOSAIC_TRY_ASSIGN(const auto gray,
                      scene.CreateMaterial({.base_color = {0.3f, 0.34f, 0.4f, 1}}));

    ecs::World &world = ecs.GetWorld();
    AddArenaColliders(world, Spawn({0, 0, 0}, plane, gray), kArenaHalfSize);
    player = Spawn(kPlayerStart, box, blue);
    AddPlayerBody(world, player, move_speed);
    SpawnCoins();

    auto &camera = world.Add<ecs::CameraComponent>(world.Create());
    camera.position = {0, 13, 12};
    camera.pitch = glm::radians(-48.0f);
    const ecs::Entity sun = world.Create();
    ecs::AddTransform(world, sun).rotation =
        glm::quat(glm::vec3(glm::radians(-50.0f), glm::radians(35.0f), 0.0f));
    world.Add<ecs::LightComponent>(sun, {.type = rhi::LightType::DIRECTIONAL, .intensity = 3.0f});
    return {};
  }

  // Also puts back the coins that were collected.
  void SpawnCoins() {
    ecs::World &world = ecs.GetWorld();
    std::vector<ecs::Entity> left;
    for (auto [entity, coin] : world.View<const Coin>()) {
      (void)coin;
      left.push_back(entity);
    }
    for (const ecs::Entity entity : left) {
      world.Destroy(entity);
    }
    for (std::size_t i = 0u; i < coin_count; ++i) {
      const f32 angle =
          2.0f * std::numbers::pi_v<f32> * static_cast<f32>(i) / static_cast<f32>(coin_count);
      const f32 radius = (i % 2u == 0u) ? 4.0f : 7.0f;
      AddCoinTrigger(world, Spawn({std::cos(angle) * radius, 0.5f, std::sin(angle) * radius},
                                  graphics->coin_mesh, graphics->coin_material));
    }
    score = {.collected = 0u, .total = coin_count};
  }

  // The physics module steps the bodies in the world; the game adds its own systems around it.
  VoidResult StartSimulation(App &app) {
    MOSAIC_TRY(app.Provide(&ecs));
    MOSAIC_TRY(app.Provide(&score));
    MOSAIC_TRY(ecs.AttachTo(app));
    const std::array used{physics::MakePhysicsModuleDesc()};
    MOSAIC_TRY(modules.ActivateModules(app, used));
    return RegisterGameplay(ecs);
  }

  VoidResult OnInit(RuntimeHost &host) {
    MOSAIC_TRY(LoadContent());
    MOSAIC_TRY(StartSimulation(host.GetApp()));
    BindInput();
    LoadPlayerFiles();
    MOSAIC_TRY(LoadLanguage());
    if (settings.fullscreen) {
      window::SetFullscreen(host.GetWindow(), true);
    }
    graphics = std::make_unique<Graphics>();
    MOSAIC_TRY_ASSIGN(graphics->device,
                      rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                              .app_name = host.Config().title}));
    rhi::RhiDevice &device = *graphics->device;
    MOSAIC_TRY(graphics->render.Initialize(device, {.width = host.FrameState().window_width,
                                                    .height = host.FrameState().window_height,
                                                    .vsync = settings.vsync}));
    MOSAIC_TRY_ASSIGN(graphics->pipeline, gfx_3d::Forward3DPipeline::Create(device, assets));
    MOSAIC_TRY(graphics->ui.Create(device, assets, graphics->render.SwapchainFormat()));
    MOSAIC_TRY(BuildLevel());
    UpdateScore();
    return {};
  }

  void OnUpdate(RuntimeHost &host, const RuntimeFrameState &frame) {
    const f32 dt = static_cast<f32>(frame.frame_dt);
    input::UpdateGamepads();
    actions.UpdateActions(dt);
    if (actions.ActionPressed(fullscreen)) {
      ToggleFullscreen(host);
    }
    StepMenu(host, frame);

    // An open menu pauses the game: its actions report nothing then, so the player stands still.
    ecs::World &world = ecs.GetWorld();
    glm::vec3 move(actions.AxisValue(move_x), 0.0f, actions.AxisValue(move_z));
    if (glm::length(move) > 1.0f) {
      move = glm::normalize(move);
    }
    world.Get<Player>(player).move = move;
    if (actions.ActionPressed(restart)) {
      host.GetApp().Query<physics::Scene>()->Teleport(world, player, kPlayerStart,
                                                      glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
      SpawnCoins();
    }
    if (score.collected != shown_score) {
      UpdateScore();
    }
    // The systems have run for this frame; now the renderer gets the poses.
    mosaic::world::UpdateTransforms(world, frame.frame_index, true);
  }

  void StepMenu(RuntimeHost &host, const RuntimeFrameState &frame) {
    if (actions.ActionPressed(menu)) {
      if (listening) {
        listening.reset();
      } else if (graphics->ui.IsMenuOpen()) {
        CloseMenu();
      } else {
        actions.PushContext(menu_context);
        graphics->ui.OpenMenu();
      }
    }

    auto step = ui::UINavigation::None;
    for (std::size_t i = 0u; i < navigation.size(); ++i) {
      if (actions.ActionPressed(navigation[i])) {
        step = static_cast<ui::UINavigation>(i + 1u);
      }
    }
    const auto chosen = graphics->ui.StepMenu(frame, step, listening.has_value());
    if (input::Keys key{}; listening && input::PollAnyPressedKey(key)) {
      ChangeKey(*listening, key);
      listening.reset();
      SavePlayerFiles();
    }
    if (chosen) {
      Choose(host, *chosen);
    }
    if (graphics->ui.IsMenuOpen()) {
      ShowMenuTexts(host);
    }
  }

  void Choose(RuntimeHost &host, MenuItem item) {
    switch (item) {
    case MenuItem::Resume:
      CloseMenu();
      break;
    case MenuItem::Fullscreen:
      ToggleFullscreen(host);
      break;
    case MenuItem::Vsync:
      if (auto changed = graphics->render.SetVsync(*graphics->device, !settings.vsync); !changed) {
        MOSAIC_LOG_WARN(LogGame, "{}", changed.error().message);
      }
      settings.vsync = graphics->render.Vsync();
      SavePlayerFiles();
      break;
    case MenuItem::Language:
      NextLanguage();
      break;
    case MenuItem::Quit:
      host.RequestExit();
      break;
    default:
      listening = item;
      break;
    }
  }

  void CloseMenu() {
    graphics->ui.CloseMenu();
    actions.PopContext();
  }

  void ToggleFullscreen(RuntimeHost &host) {
    settings.fullscreen = !window::IsFullscreen(host.GetWindow());
    window::SetFullscreen(host.GetWindow(), settings.fullscreen);
    SavePlayerFiles();
  }

  void NextLanguage() {
    const auto current = std::ranges::find(languages, settings.language);
    const bool last = current == languages.end() || current + 1 == languages.end();
    settings.language = last ? languages.front() : *(current + 1);
    if (auto loaded = LoadLanguage(); !loaded) {
      MOSAIC_LOG_WARN(LogGame, "{}", loaded.error().message);
    }
    SavePlayerFiles();
    UpdateScore();
  }

  void ShowMenuTexts(RuntimeHost &host) {
    const auto on_off = [&](bool on) { return texts.Get(on ? "on" : "off"); };
    graphics->ui.SetMenuTitle(texts.Get("menu.title"));
    graphics->ui.SetMenuText(MenuItem::Resume, texts.Get("menu.resume"));
    graphics->ui.SetMenuText(
        MenuItem::Fullscreen,
        texts.Format("menu.fullscreen", {on_off(window::IsFullscreen(host.GetWindow()))}));
    graphics->ui.SetMenuText(MenuItem::Vsync, texts.Format("menu.vsync", {on_off(settings.vsync)}));
    graphics->ui.SetMenuText(MenuItem::Language,
                             texts.Format("menu.language", {texts.Get("language")}));
    graphics->ui.SetMenuText(MenuItem::Quit, texts.Get("menu.quit"));
    constexpr std::array kTexts{"menu.left", "menu.right", "menu.up", "menu.down", "menu.restart"};
    const GameKeys keys = ReadKeys();
    for (std::size_t i = 0u; i < keys.size(); ++i) {
      const auto item = static_cast<MenuItem>(static_cast<std::size_t>(MenuItem::Left) + i);
      const std::string shown =
          listening == item ? texts.Get("menu.press_key") : input::KeyDisplayName(keys[i]);
      graphics->ui.SetMenuText(item, texts.Format(kTexts[i], {shown}));
    }
  }

  void UpdateScore() {
    shown_score = score.collected;
    graphics->ui.SetScore(score.collected == score.total
                              ? texts.Format("won", {input::KeyDisplayName(ReadKeys().back())})
                              : texts.Format("score", {std::to_string(score.collected),
                                                       std::to_string(score.total)}));
  }

  VoidResult OnResize(RuntimeHost &, u32 width, u32 height) {
    return graphics->render.Resize(*graphics->device, width, height);
  }

  VoidResult OnRender(RuntimeHost &, const RuntimeFrameState &state) {
    Graphics &g = *graphics;
    return g.render.RenderFrame(*g.device, [&](gfx::FrameBuilder &frame) -> VoidResult {
      const f32 aspect = static_cast<f32>(frame.Width()) / static_cast<f32>(frame.Height());
      gfx_3d::EcsFrameInputs view;
      gfx_3d::EcsRenderSync::SyncFrame(ecs.GetWorld(), g.scene, lights, aspect, view);

      MOSAIC_TRY(g.pipeline.AddToGraph(
          frame, {.scene = &g.scene, .camera = view.camera, .sun = view.sun, .lights = lights}));
      g.ui.AddToGraph(*g.device, frame);
      screenshot.AddToGraph(*g.device, frame, frame.ImportSwapchain(), state.frame_index);
      return {};
    });
  }

  VoidResult OnShutdown(RuntimeHost &host) {
    if (graphics && graphics->device) {
      graphics->render.WaitIdle(*graphics->device);
      if (auto saved = screenshot.Finish(); !saved) {
        std::fprintf(stderr, "%s\n", saved.error().message.c_str());
        host.RequestExit(1);
      }
    }
    graphics.reset(); // Before the window closes.
    return modules.DeactivateAll(host.GetApp());
  }
};

} // namespace

int main(int argc, char **argv) {
  Game game;
  RuntimeHost host;
  RuntimeHostConfig config;
  config.title = kTitle;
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
