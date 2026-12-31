#include <mosaic/standalone/standalone.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <mosaic/app/app.hpp>
#include <mosaic/app/runtime_host.hpp>
#include <mosaic/app/schedule.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/core/json_reflect.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>
#include <mosaic/gfx_2d/renderer_2d_pass.hpp>
#include <mosaic/gfx_2d/scene_2d_assets.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>
#include <mosaic/gfx_3d/scene_components.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/platform/window.hpp>
#include <mosaic/rhi/rhi_device.hpp>
#include <mosaic/scene/scene.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/ui/app_view.hpp>
#include <mosaic/ui/module.hpp>

namespace mosaic::standalone {

namespace {

namespace fs = std::filesystem;

MOSAIC_LOG_CATEGORY(LogStandalone, "Standalone", ::mosaic::logging::Priority::Info);

constexpr std::string_view kSceneFlag = "--scene";

[[nodiscard]] std::string Utf8(const fs::path &path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

/* The packs directly in one directory, sorted by path. */
[[nodiscard]] VoidResult FindPacks(const fs::path &directory, std::vector<std::string> &found) {
  std::error_code ec;
  std::vector<std::string> packs;
  for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code ignored;
    if (it->is_directory(ignored) ? fs::is_regular_file(it->path() / "pack.json", ignored)
                                  : it->path().extension() == ".zip") {
      packs.push_back(Utf8(it->path()));
    }
  }
  if (ec) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound,
              "Cannot list the content in '" + Utf8(directory) + "': " + ec.message()});
  }
  std::ranges::sort(packs);
  std::ranges::move(packs, std::back_inserter(found));
  return {};
}

[[nodiscard]] VoidResult MountContent(Assets &assets, const std::string &configured) {
  const fs::path directory =
      configured.empty()
          ? PathFromUtf8<fs::path>(platform::GetExecutablePath()).parent_path() / "content"
          : PathFromUtf8<fs::path>(configured);
  std::vector<std::string> packs;
  MOSAIC_TRY(FindPacks(directory, packs));
  std::error_code ec;
  if (const fs::path mods = directory / "mods"; fs::is_directory(mods, ec)) {
    MOSAIC_TRY(FindPacks(mods, packs));
  }
  if (packs.empty()) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "There is no pack in '" + Utf8(directory) + "'"});
  }
  const std::vector<std::string_view> paths(packs.begin(), packs.end());
  MOSAIC_TRY(assets.MountPackSet(paths));
  return {};
}

[[nodiscard]] Result<std::string> SceneArgument(int argc, const char *const *argv,
                                                std::string scene) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view argument = argv[i];
    if (!argument.starts_with(kSceneFlag)) {
      continue;
    }
    const std::string_view rest = argument.substr(kSceneFlag.size());
    if (rest.empty() && i + 1 < argc) {
      scene = argv[++i];
    } else if (rest.size() > 1u && rest.front() == '=') {
      scene = rest.substr(1u);
    } else if (rest.empty() || rest == "=") {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "--scene needs the path of a scene"});
    }
  }
  return scene;
}

/* Empty when the system has no place for the data of a user. */
[[nodiscard]] std::string SettingsPath(const std::string &title) {
  const std::string directory = platform::fs::UserDataDir(title);
  return directory.empty() ? directory : directory + "/settings.json";
}

[[nodiscard]] bool EncodesSrgb(rhi::Format format) noexcept {
  return format == rhi::Format::B8G8R8A8_UNORM_SRGB || format == rhi::Format::R8G8B8A8_UNORM_SRGB;
}

/* Everything on the GPU. The device must be idle when it goes. */
struct Graphics {
  explicit Graphics(std::unique_ptr<rhi::RhiDevice> gpu) : device(std::move(gpu)) {}
  Graphics(const Graphics &) = delete;
  Graphics &operator=(const Graphics &) = delete;
  ~Graphics() {
    context.WaitIdle(*device);
    (void)device->CollectGarbage();
    ui.Destroy();
    ui_assets.reset();
    meshes.reset();
    pipeline.Destroy();
    gfx::DestroyProceduralIbl(*device, sky);
    scene.DestroyAll(*device);
    context.Destroy(*device);
  }

  [[nodiscard]] VoidResult Create(const RuntimeHost &host, const Assets &assets, bool vsync) {
    MOSAIC_TRY(context.Initialize(*device, {.width = host.FrameState().window_width,
                                            .height = host.FrameState().window_height,
                                            .vsync = vsync,
                                            .enable_gpu_profiler = false,
                                            .create_swapchain = true}));
    MOSAIC_TRY_ASSIGN(gfx::StagingUploader uploader, gfx::StagingUploader::Create(*device));
    MOSAIC_TRY_ASSIGN(rhi::CommandEncoder encoder, device->BeginCommands(rhi::QueueType::Graphics));
    MOSAIC_TRY_ASSIGN(sky, gfx::GenerateProceduralSkyIbl(*device, uploader, encoder));
    MOSAIC_TRY_ASSIGN(const rhi::TimelinePoint uploaded,
                      uploader.Submit(*device, std::move(encoder)));
    MOSAIC_TRY(device->Wait(uploaded));

    MOSAIC_TRY_ASSIGN(
        pipeline,
        gfx_3d::Forward3DPipeline::Create(
            *device, assets,
            {.debug_draw = false, .hud = false, .aa_mode = gfx_3d::AntiAliasingMode::Fxaa}));
    const rhi::Format format = context.SwapchainFormat();
    MOSAIC_TRY_ASSIGN(
        ui, gfx_2d::Renderer2DPass::Create(
                *device, assets, {.target_format = format, .encode_srgb = !EncodesSrgb(format)}));
    MOSAIC_TRY_ASSIGN(gfx_2d::Scene2DAssets loaded_ui,
                      gfx_2d::Scene2DAssets::Create(*device, assets));
    ui_assets.emplace(std::move(loaded_ui));
    MOSAIC_TRY_ASSIGN(gfx_3d::MeshAssets loaded_meshes,
                      gfx_3d::MeshAssets::Create(*device, scene, assets));
    meshes.emplace(std::move(loaded_meshes));
    return {};
  }

  [[nodiscard]] VoidResult Draw(ecs::World &world, const ui::AppView &view,
                                gfx::ScreenshotOption &screenshot, u64 frame_index) {
    MOSAIC_TRY(meshes->Update(world));
    MOSAIC_TRY(ui_assets->Update());
    MOSAIC_TRY_ASSIGN(gfx::FrameBuilder frame, context.BeginFrame(*device));
    if (frame.IsSkipped()) {
      return {};
    }
    gfx_3d::EcsRenderSync::SubmitRenderables(world, scene);

    gfx_3d::Forward3DFrameInput input{};
    input.scene = &scene;
    /* A scene without any light gets a default sun, so that it is not black. */
    for ([[maybe_unused]] auto [entity, light] : world.View<const ecs::LightComponent>()) {
      input.sun.intensity = 0.0f;
      break;
    }
    gfx_3d::EcsRenderSync::ExtractLightsAndSun(world, lights, input.sun);
    input.lights = lights;
    const f32 aspect =
        static_cast<f32>(frame.Width()) / static_cast<f32>(std::max(frame.Height(), 1u));
    const bool has_camera = gfx_3d::EcsRenderSync::ExtractActiveCamera(world, aspect, input.camera);
    if (!has_camera && !std::exchange(reported_camera, true)) {
      MOSAIC_LOG_WARN(LogStandalone, "The scene has no camera; it is seen from the origin");
    }
    input.ibl = gfx_3d::IblInput::From(sky);
    input.post.vignette_strength = 0.0f;

    if (view.size_px.x > 0.0f && view.size_px.y > 0.0f) {
      input.before_hud = [&](gfx::FrameBuilder &graph, const gfx_3d::Forward3DTargets &targets) {
        (void)ui.AddToGraph(graph, {.target = targets.output,
                                    .world = &world,
                                    .pass_name = "Ui",
                                    .clear_target = false,
                                    .scene = {.viewport_px = view.size_px},
                                    .assets = &*ui_assets});
      };
    }
    MOSAIC_TRY(pipeline.AddToGraph(frame, input));
    screenshot.AddToGraph(*device, frame, frame.ImportSwapchain(), frame_index);
    return context.EndFrame(*device, frame);
  }

  std::unique_ptr<rhi::RhiDevice> device;
  gfx::RenderContext context{};
  gfx::ProceduralIblResources sky{};
  gfx_3d::GpuScene scene{};
  gfx_3d::Forward3DPipeline pipeline{};
  gfx_2d::Renderer2DPass ui{};
  std::optional<gfx_2d::Scene2DAssets> ui_assets{};
  std::optional<gfx_3d::MeshAssets> meshes{};
  std::vector<gfx_3d::GpuLight> lights{};
  bool reported_camera = false;
};

struct Program {
  const RunConfig &config;
  std::string startup_scene{};
  std::string settings_path{};
  Settings settings{};
  Settings applied_settings{};
  gfx::ScreenshotOption screenshot{};
  Assets assets{};
  ModuleManager engine_modules{};
  ModuleManager modules{};
  std::unique_ptr<Graphics> graphics{};
  bool started = false;
  /* The message of the error that ended the program. */
  std::optional<std::string> failure{};

  void LoadSettings() {
    settings = config.settings;
    if (!screenshot.Requested()) {
      settings_path = SettingsPath(config.title);
    }
    if (!settings_path.empty()) {
      if (const VoidResult loaded = core::LoadJson(settings, settings_path);
          !loaded && loaded.error().category != ErrorCategory::FileNotFound) {
        MOSAIC_LOG_WARN(LogStandalone, "Ignoring the settings in '{}': {}", settings_path,
                        loaded.error().message);
      }
    }
    applied_settings = settings;
  }

  /* What the window refuses goes back to what it was. */
  void ApplySettings(const RuntimeHost &host) {
    if (settings == applied_settings) {
      return;
    }
    if (graphics && settings.vsync != applied_settings.vsync) {
      if (const VoidResult set = graphics->context.SetVsync(*graphics->device, settings.vsync);
          !set) {
        MOSAIC_LOG_WARN(LogStandalone, "Changing vsync failed: {}", set.error().message);
        settings.vsync = applied_settings.vsync;
      }
    }
    if (graphics && settings.fullscreen != applied_settings.fullscreen &&
        !window::SetFullscreen(host.GetWindow(), settings.fullscreen)) {
      MOSAIC_LOG_WARN(LogStandalone, "The window system refuses to change fullscreen");
      settings.fullscreen = applied_settings.fullscreen;
    }
    applied_settings = settings;
    if (!settings_path.empty()) {
      if (const VoidResult saved = core::SaveJson(settings, settings_path); !saved) {
        MOSAIC_LOG_WARN(LogStandalone, "Saving the settings failed: {}", saved.error().message);
      }
    }
  }

  [[nodiscard]] VoidResult Start(RuntimeHost &host) {
    MOSAIC_TRY(MountContent(assets, config.content_directory));
    App &app = host.GetApp();
    if (host.HasWindow()) {
      MOSAIC_TRY_ASSIGN(std::unique_ptr<rhi::RhiDevice> device,
                        rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                                .validation = false,
                                                .app_name = host.Config().title}));
      graphics = std::make_unique<Graphics>(std::move(device));
      MOSAIC_TRY(graphics->Create(host, assets, settings.vsync));
      MOSAIC_TRY(app.Provide(&*graphics->meshes));
    }

    MOSAIC_TRY(RegisterRealtimeStages(app.MainSchedule()));
    MOSAIC_TRY(app.Provide(&assets));
    MOSAIC_TRY(app.Provide(&settings));
    MOSAIC_TRY_ASSIGN(auto *types, app.EmplaceResource<serialize::TypeRegistry>());
    MOSAIC_TRY(gfx_3d::RegisterSceneComponents(*types));
    MOSAIC_TRY_ASSIGN(auto *runtime, app.EmplaceResource<ecs::EcsRuntime>());
    MOSAIC_TRY(runtime->RegisterSystem(std::make_unique<world::TransformSystem>()));

    std::vector<ModuleDesc> catalog(config.engine_modules.begin(), config.engine_modules.end());
    if (const ModuleDesc ui = ui::MakeUiModuleDesc();
        !std::ranges::contains(catalog, ui.id, &ModuleDesc::id)) {
      catalog.push_back(ui);
    }
    MOSAIC_TRY(engine_modules.ActivateModules(app, catalog));
    MOSAIC_TRY(modules.ActivateModules(app, config.modules));

    ecs::World &world = runtime->GetWorld();
    if (!startup_scene.empty()) {
      MOSAIC_TRY_ASSIGN(const std::vector<u8> bytes, assets.ReadBytes(startup_scene));
      const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
      if (auto loaded = scene::InstantiateSceneFromJsonText(world, text, *types); !loaded) {
        return std::unexpected(std::move(loaded.error()).WithContext(startup_scene));
      }
    }

    /* Before the systems of the world, which see where it is shown in the same frame. */
    MOSAIC_TRY(app.MainSchedule().AddSystem("FrameUpdate", "standalone.view",
                                            [&host, &world](App &running) -> VoidResult {
                                              StepView(host, world, *running.Query<ui::AppView>());
                                              return {};
                                            }));
    MOSAIC_TRY(runtime->Rebuild());
    MOSAIC_TRY(runtime->AttachTo(app));
    started = true;
    return {};
  }

  static void StepView(const RuntimeHost &host, ecs::World &world, ui::AppView &view) {
    ui::AppViewInput input{};
    if (host.HasWindow() && !host.FrameState().window_minimized) {
      input.size_px = {static_cast<f32>(host.FrameState().window_width),
                       static_cast<f32>(host.FrameState().window_height)};
      i32 x = 0;
      i32 y = 0;
      input::GetMousePosition(&x, &y);
      input.mouse_px = {static_cast<f32>(x), static_cast<f32>(y)};
      input.mouse = input.keyboard = window::IsFocused(host.GetWindow());
    }
    ui::StepAppView(world, view, input);
  }

  void Render(RuntimeHost &host, const RuntimeFrameState &state) {
    App &app = host.GetApp();
    ecs::World &world = app.Query<ecs::EcsRuntime>()->GetWorld();
    world::UpdateTransforms(world, state.frame_index, false);
    ApplySettings(host);
    if (!graphics) {
      return;
    }
    if (const VoidResult drawn =
            graphics->Draw(world, *app.Query<ui::AppView>(), screenshot, state.frame_index);
        !drawn) {
      Fail(host, drawn.error());
    }
  }

  void Stop(RuntimeHost &host) {
    if (started) {
      ApplySettings(host);
    }
    App &app = host.GetApp();
    if (auto *runtime = app.Query<ecs::EcsRuntime>()) {
      runtime->Detach();
    }
    for (ModuleManager *const active : {&modules, &engine_modules}) {
      if (const VoidResult stopped = active->DeactivateAll(app); !stopped) {
        Fail(host, stopped.error());
      }
    }
    if (graphics) {
      graphics->context.WaitIdle(*graphics->device);
      /* A start that failed has rendered nothing, and its own error is the one to report. */
      if (const VoidResult taken = screenshot.Finish(); !taken && started) {
        Fail(host, taken.error());
      }
      app.Unprovide<gfx_3d::MeshAssets>();
      graphics.reset();
    }
  }

  void Fail(RuntimeHost &host, const Error &error) {
    if (!failure) {
      Report(error);
      failure = error.message;
    }
    host.RequestExit(1);
  }

  static void Report(const Error &error) {
    MOSAIC_LOG_ERROR(LogStandalone, "{}", error.message);
    std::fprintf(stderr, "%s\n", error.message.c_str());
  }
};

} /* namespace */

int Run(const RunConfig &config, int argc, const char *const *argv) {
  Program program{.config = config};
  auto scene = SceneArgument(argc, argv, config.startup_scene);
  if (!scene) {
    Program::Report(scene.error());
    return 1;
  }
  program.startup_scene = std::move(*scene);
  if (const VoidResult parsed = program.screenshot.ParseArgs(argc, argv); !parsed) {
    Program::Report(parsed.error());
    return 1;
  }

  RuntimeHostConfig host_config{};
  if (const VoidResult parsed = ParseRuntimeHostCliArgs(argc, argv, host_config); !parsed) {
    Program::Report(parsed.error());
    return 1;
  }
  const bool attended =
      !host_config.headless && host_config.max_frames == 0u && !program.screenshot.Requested();
  program.LoadSettings();

  host_config.title = config.title;
  host_config.width = config.width;
  host_config.height = config.height;
  host_config.fixed_frame_time = program.screenshot.Requested();
  if (program.settings.fullscreen) {
    host_config.window_flags = window::Flags::Fullscreen;
  }
  /* One thread is this one; content is read on the others. */
  host_config.app_config.worker_threads = std::max(std::thread::hardware_concurrency(), 3u) - 1u;

  RuntimeHostCallbacks callbacks{};
  callbacks.on_init = [&program](RuntimeHost &host) { return program.Start(host); };
  callbacks.on_render = [&program](RuntimeHost &host, const RuntimeFrameState &state) {
    program.Render(host, state);
  };
  callbacks.on_resize = [&program](RuntimeHost &, u32 width, u32 height) {
    if (program.graphics && width > 0u && height > 0u) {
      (void)program.graphics->context.Resize(*program.graphics->device, width, height);
    }
  };
  callbacks.on_shutdown = [&program](RuntimeHost &host) { program.Stop(host); };

  RuntimeHost host;
  if (const VoidResult ran = host.Run(host_config, std::move(callbacks), argc, argv); !ran) {
    Program::Report(ran.error());
    program.failure = ran.error().message;
  }
  if (!program.failure) {
    return host.ExitCode();
  }
  if (attended) {
    window::ShowError(config.title, *program.failure);
  }
  return 1;
}

} /* namespace mosaic::standalone */
