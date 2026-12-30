#include "host/editor_host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include <imgui.h>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/platform/events.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "host/editor_content.hpp"
#include "host/editor_options.hpp"
#include "host/editor_services.hpp"
#include "host/native_dialogs.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/file_actions.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/recovery.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_shell/editor_shell.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/shell_passes.hpp"
#include "modules/editor_theme/theme_choice.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/ui_motion.hpp"
#include "rhi_imgui/imgui_platform.hpp"
#include "rhi_imgui/imgui_renderer.hpp"
#include "scene_view/scene_view.hpp"

namespace mosaic::editor {

namespace {

MOSAIC_LOG_CATEGORY(LogEditor, "Editor", ::mosaic::logging::Priority::Info);

constexpr const char *kAppName = "MosaicEditor";
constexpr f32 kFocusFadeSeconds = 0.2f;
constexpr u32 kMaxConsecutiveDrawFailures = 5u;

using Clock = std::chrono::steady_clock;

[[nodiscard]] f32 Milliseconds(Clock::duration time) noexcept {
  return std::chrono::duration<f32, std::milli>(time).count();
}

struct ImGuiContextDeleter {
  void operator()(ImGuiContext *context) const noexcept { ImGui::DestroyContext(context); }
};

// Members are declared in creation order, so that they are destroyed in reverse.
class EditorHost {
public:
  EditorHost(EditorOptions options, std::span<const ModuleDesc> modules)
      : options_(std::move(options)), modules_(modules) {}

  gfx::ScreenshotOption screenshot{};

  [[nodiscard]] VoidResult Init(RuntimeHost &host) {
    const std::string user_dir = platform::fs::UserDataDir(kAppName);
    // A capture does not depend on how the user left the editor, and leaves no trace in it.
    paths_ = {.program = PathNextToExecutable({}),
              .user = user_dir,
              .state = screenshot.Requested() ? std::string() : user_dir};
    MOSAIC_TRY_ASSIGN(const std::vector<std::string> skipped,
                      MountEditorContent(content_.assets, user_dir + "/theme_mods"));
    for (const std::string &reason : skipped)
      MOSAIC_LOG_WARN(LogEditor, "Theme mod skipped: {}", reason);

    MOSAIC_TRY_ASSIGN(device_, rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                                       .validation = options_.gpu_validation,
                                                       .app_name = kAppName}));
    MOSAIC_TRY(
        render_.Initialize(*device_, {.width = host.FrameState().window_width,
                                      .height = host.FrameState().window_height,
                                      .vsync = options_.vsync,
                                      .composite_alpha = rhi::CompositeAlpha::PreMultiplied}));
    services_.emplace(*device_, render_, reloader_);
    if (auto watched =
            reloader_.WatchDirectory(PathNextToExecutable("content/editor_base/shaders"));
        !watched) {
      MOSAIC_LOG_WARN(LogEditor, "Editor shaders do not hot reload: {}", watched.error().message);
    }

    MOSAIC_TRY_ASSIGN(scene_view_shared_,
                      SceneViewShared::Create(*device_, content_.assets, reloader_));
    MOSAIC_TRY(InitUi(host));
    project_ = std::make_unique<ProjectManager>(PathNextToExecutable("content/engine"));
    if (!options_.project.empty())
      MOSAIC_TRY(project_->Open(options_.project));

    App &app = host.GetApp();
    MOSAIC_TRY(RegisterRealtimeStages(app.MainSchedule()));
    MOSAIC_TRY(app.Provide(&paths_));
    MOSAIC_TRY(app.Provide(&content_));
    MOSAIC_TRY(app.Provide(&*services_));
    MOSAIC_TRY(app.Provide(scene_view_shared_.get()));
    MOSAIC_TRY(app.Provide(&registry_));
    MOSAIC_TRY(app.Provide(&fonts_));
    MOSAIC_TRY(app.Provide(theme_.get()));
    MOSAIC_TRY(app.Provide(project_.get()));
    MOSAIC_TRY(app.Provide<FileDialogs>(&dialogs_));
    MOSAIC_TRY(module_manager_.ActivateModules(app, modules_));
    if (auto *files = app.Query<FileActions>(); files && !paths_.state.empty())
      files->SetRecentFile(paths_.state + "/recent_projects.json");
    if (auto *code = app.Query<CodeEditorService>(); code && !paths_.state.empty()) {
      if (const VoidResult loaded = code->SetSettingsFile(paths_.state + "/code_editor.json");
          !loaded) {
        MOSAIC_LOG_WARN(LogEditor, "Code editor settings ignored: {}", loaded.error().message);
      }
    }
    MOSAIC_TRY_ASSIGN(shell_, EditorShell::Create({.app = app,
                                                   .content = content_.assets,
                                                   .window = host.GetWindow(),
                                                   .user_directory = paths_.state}));
    if (auto *recovery = app.Query<Recovery>(); recovery && !paths_.state.empty())
      recovery->Start(paths_.state + "/recovery");
    // Only now is there somebody to show it.
    if (auto *files = app.Query<FileActions>())
      files->ReportConfig();
    return {};
  }

  /// Whether the window may close now. If not, the user is asked, and closing goes on from there.
  [[nodiscard]] bool ConfirmClose(RuntimeHost &host) {
    // Without the shell there is nobody to ask.
    auto *unsaved = shell_ ? host.GetApp().Query<UnsavedChanges>() : nullptr;
    if (!unsaved)
      return true;
    unsaved->Guard({}, [&host] { host.RequestExit(); });
    if (!unsaved->IsAsking())
      return true;
    if (window::IsMinimized(host.GetWindow()))
      window::Restore(host.GetWindow());
    return false;
  }

  void Resize(RuntimeHost &host, u32 width, u32 height) {
    // The surface of a minimized window has no size; restoring it resizes again.
    if (!render_.IsReady() || window::IsMinimized(host.GetWindow()))
      return;
    if (auto resized = render_.Resize(*device_, width, height); !resized)
      MOSAIC_LOG_ERROR(LogEditor, "Resizing to {}x{} failed: {}", width, height,
                       resized.error().message);
  }

  void Render(RuntimeHost &host, const RuntimeFrameState &state) {
    if (auto *recovery = host.GetApp().Query<Recovery>())
      recovery->Update(static_cast<f32>(state.frame_dt));
    registry_.Update(host.GetApp(), static_cast<f32>(state.frame_dt));
    if (state.window_minimized) {
      frame_begun_.reset();
      return;
    }
    if (auto drawn = DrawFrame(host, state); !drawn) {
      ++consecutive_draw_failures_;
      MOSAIC_LOG_ERROR(LogEditor, "Drawing the frame failed ({}/{}): {}",
                       consecutive_draw_failures_, kMaxConsecutiveDrawFailures,
                       drawn.error().message);
      if (auto *notices = host.GetApp().Query<Notifications>()) {
        notices->Post("host.render", NoticeLevel::Error, "Drawing the frame failed",
                      drawn.error().message);
      }
      if (consecutive_draw_failures_ >= kMaxConsecutiveDrawFailures) {
        gave_up_ = true;
        if (auto *recovery = host.GetApp().Query<Recovery>())
          recovery->WriteNow();
        host.RequestExit(1);
      }
    } else {
      consecutive_draw_failures_ = 0u;
    }
  }

  void Shutdown(RuntimeHost &host) {
    if (!device_)
      return;
    render_.WaitIdle(*device_);
    shell_.reset();
    if (auto *recovery = host.GetApp().Query<Recovery>(); recovery && !gave_up_)
      recovery->Finish();
    if (auto stopped = module_manager_.DeactivateAll(host.GetApp()); !stopped)
      MOSAIC_LOG_ERROR(LogEditor, "Module shutdown failed: {}", stopped.error().message);
    if (auto written = screenshot.Finish(); !written) {
      MOSAIC_LOG_ERROR(LogEditor, "Screenshot failed: {}", written.error().message);
      host.RequestExit(1);
    }
    App &app = host.GetApp();
    app.Unprovide<FileDialogs>();
    app.Unprovide<ProjectManager>();
    app.Unprovide<ThemeService>();
    app.Unprovide<EditorFonts>();
    app.Unprovide<UiRegistry>();
    app.Unprovide<SceneViewShared>();
    app.Unprovide<GraphicsServices>();
    app.Unprovide<EditorContent>();
    app.Unprovide<EditorPaths>();
    scene_view_shared_.reset();
    shell_passes_.Destroy();
    imgui_renderer_.Destroy();
    imgui_platform_.Destroy();
    imgui_context_.reset();
    reloader_.Clear();
    render_.Destroy(*device_);
    services_.reset();
    device_.reset();
  }

private:
  [[nodiscard]] VoidResult InitUi(RuntimeHost &host) {
    IMGUI_CHECKVERSION();
    imgui_context_.reset(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigDockingTransparentPayload = true;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.IniFilename = nullptr; // layouts belong to workspaces

    MOSAIC_TRY(CreateTheme());
    if (auto watched = theme_->WatchDirectory(PathNextToExecutable("content/editor_base/themes"));
        !watched) {
      MOSAIC_LOG_WARN(LogEditor, "Themes do not hot reload: {}", watched.error().message);
    }
    MOSAIC_TRY_ASSIGN(fonts_, LoadEditorFonts(content_.assets, theme_->Current().typography));
    UpdateScale(host.GetWindow());
    ApplyEditorStyle(theme_->Current(), ui_scale_);
    MOSAIC_TRY(ApplySystemBackdrop(host.GetWindow()));

    MOSAIC_TRY_ASSIGN(imgui_platform_, ImGuiPlatform::Create(host.GetWindow()));
    const rhi::Format format = render_.SwapchainFormat();
    MOSAIC_TRY_ASSIGN(imgui_renderer_, ImGuiRenderer::Create(*device_, content_.assets, format));
    MOSAIC_TRY_ASSIGN(shell_passes_, ShellPasses::Create(*device_, content_.assets, format));
    imgui_renderer_.AttachHotReload(reloader_);
    shell_passes_.AttachHotReload(reloader_);
    return {};
  }

  // A theme that was asked for must load. The one of the last time may be gone, with its mod.
  [[nodiscard]] VoidResult CreateTheme() {
    if (options_.theme.empty()) {
      const std::string chosen = LoadThemeChoice(paths_.state);
      if (auto created = ThemeService::Create(content_.assets, chosen)) {
        theme_ = std::move(*created);
        return {};
      } else {
        MOSAIC_LOG_WARN(LogEditor, "The theme '{}' does not load: {}", chosen,
                        created.error().message);
      }
    }
    MOSAIC_TRY_ASSIGN(theme_, ThemeService::Create(content_.assets, options_.theme.empty()
                                                                        ? kDefaultTheme
                                                                        : options_.theme));
    return {};
  }

  // Returns whether the scale changed.
  bool UpdateScale(window::WindowHandle window) {
    const f32 scale =
        options_.ui_scale > 0.0f ? options_.ui_scale : window::GetContentScale(window);
    return std::exchange(ui_scale_, scale) != scale;
  }

  // Puts the theme's material behind the window. see_through_ tells whether it can show, which
  // takes the material, a transparent window and a swapchain that keeps alpha.
  [[nodiscard]] VoidResult ApplySystemBackdrop(window::WindowHandle window) {
    const ThemeTokens &theme = theme_->Current();
    const auto applied = std::pair(theme.backdrop.os_effect, theme.polarity);
    if (system_backdrop_ == applied)
      return {};
    window::BackdropEffect effect = window::BackdropEffect::None;
    if (theme.backdrop.os_effect == OsBackdrop::Acrylic)
      effect = window::BackdropEffect::Acrylic;
    else if (theme.backdrop.os_effect == OsBackdrop::Mica)
      effect = window::BackdropEffect::Mica;
    MOSAIC_TRY_ASSIGN(const rhi::CompositeAlpha alpha,
                      device_->GetSwapchainCompositeAlpha(render_.Swapchain()));
    const bool set =
        window::SetBackdropEffect(window, effect, theme.polarity == ThemePolarity::Dark);
    see_through_ = set && effect != window::BackdropEffect::None && window::IsTransparent(window) &&
                   alpha != rhi::CompositeAlpha::Opaque;
    if (!set)
      MOSAIC_LOG_INFO(LogEditor, "The system has no window backdrop; the gradient is drawn opaque");
    system_backdrop_ = applied;
    return {};
  }

  [[nodiscard]] VoidResult DrawFrame(RuntimeHost &host, const RuntimeFrameState &state) {
    const f32 dt = static_cast<f32>(state.frame_dt);
    (void)reloader_.PollAndReload(*device_, dt);
    const bool rescaled = UpdateScale(host.GetWindow());
    const bool theme_changed = theme_->Update(dt);
    if (rescaled || theme_changed)
      ApplyEditorStyle(theme_->Current(), ui_scale_);
    if (theme_changed)
      MOSAIC_TRY(ApplySystemBackdrop(host.GetWindow()));
    const f32 focus_target = window::IsFocused(host.GetWindow()) ? 1.0f : 0.0f;
    const f32 focus_step = dt / kFocusFadeSeconds;
    focus_ += std::clamp(focus_target - focus_, -focus_step, focus_step);
    // The lights rest with the window, and for those who do not want things to move.
    if (!ReducedMotion())
      light_phase_ = std::fmod(light_phase_ + focus_ * theme_->Current().backdrop.light_speed *
                                                  std::min(dt, 0.1f) / kLightCycleSeconds,
                               1.0f);

    const Clock::time_point worked = Clock::now();
    MOSAIC_TRY_ASSIGN(gfx::FrameBuilder frame, render_.BeginFrame(*device_));
    if (frame.IsSkipped()) {
      frame_begun_.reset();
      return {};
    }
    const Clock::time_point begun = Clock::now();
    services_->times = {};
    if (frame_begun_) {
      services_->times = {.frame_ms = Milliseconds(begun - *frame_begun_),
                          .cpu_ms = std::max(Milliseconds(worked - *frame_begun_) -
                                                 static_cast<f32>(render_.LastPresentMs()),
                                             0.0f)};
    }
    frame_begun_ = begun;

    imgui_platform_.NewFrame(frame.Width(), frame.Height(), dt);
    ImGui::NewFrame();
    UiFrame ui(host.GetApp(), frame, dt);
    shell_->Draw(ui, ui_scale_);
    ImGui::Render();
    imgui_platform_.AllowInputThrough(ui.AllowGameMouse(), ui.AllowGameKeyboard());
    imgui_platform_.EndFrame();

    const gfx::GraphHandle screen = frame.ImportSwapchain();
    Compose(frame, ui, screen);
    screenshot.AddToGraph(*device_, frame, screen, state.frame_index);
    return render_.EndFrame(*device_, frame, std::exchange(services_->capture, nullptr));
  }

  void Compose(gfx::FrameBuilder &frame, const UiFrame &ui, gfx::GraphHandle screen) {
    const ImDrawData &draw_data = *ImGui::GetDrawData();
    const ThemeTokens &theme = theme_->Current();
    imgui_renderer_.Prepare(frame, draw_data);

    const std::vector<GlassSlice> slices = ImGuiRenderer::PlanGlassLayers(draw_data);
    const bool any_glass = std::ranges::any_of(slices, &GlassSlice::uses_backdrop);
    if (!any_glass) {
      shell_passes_.AddBackdrop(frame, {.target = screen,
                                        .backdrop = &theme.backdrop,
                                        .focus = focus_,
                                        .light_phase = light_phase_,
                                        .opaque_target = !see_through_});
      imgui_renderer_.AddToGraph(
          frame, {.draw_data = &draw_data, .target = screen, .sampled = ui.Sampled()});
      return;
    }
    const gfx::GraphHandle base = frame.Target("UiBase", frame.SwapchainFormat());
    shell_passes_.AddBackdrop(frame, {.target = base,
                                      .backdrop = &theme.backdrop,
                                      .focus = focus_,
                                      .light_phase = light_phase_,
                                      .opaque_target = !see_through_});
    gfx::GraphHandle blurred{};
    u32 blur_layer = 0u;
    for (size_t i = 0u; i < slices.size(); ++i) {
      const GlassSlice &slice = slices[i];
      const bool is_last = i + 1u == slices.size();
      const u32 layer_idx = slice.uses_backdrop ? blur_layer++ : 0u;
      if (slice.uses_backdrop) {
        blurred = shell_passes_.AddBlur(frame, base,
                                        theme.glass_overlays.blur_radius_px * ui_scale_, layer_idx);
      }
      gfx::GraphHandle target = base;
      if (is_last) {
        shell_passes_.AddCopy(frame, base, screen);
        target = screen;
      }
      imgui_renderer_.AddToGraph(frame,
                                 {.draw_data = &draw_data,
                                  .target = target,
                                  .sampled = ui.Sampled(),
                                  .backdrop = slice.uses_backdrop ? blurred : gfx::GraphHandle{},
                                  .cmd_begin = slice.first_cmd,
                                  .cmd_end = slice.end_cmd,
                                  .pass_index = layer_idx});
    }
  }

  EditorOptions options_{};
  std::span<const ModuleDesc> modules_{};
  EditorPaths paths_{};
  EditorContent content_{};
  NativeDialogs dialogs_{};
  EditorFonts fonts_{};
  std::unique_ptr<rhi::RhiDevice> device_{};
  gfx::RenderContext render_{};
  gfx::ShaderHotReloader reloader_{};
  std::optional<GraphicsServices> services_{};
  std::unique_ptr<SceneViewShared> scene_view_shared_{};
  std::unique_ptr<ImGuiContext, ImGuiContextDeleter> imgui_context_{};
  ImGuiPlatform imgui_platform_{};
  ImGuiRenderer imgui_renderer_{};
  ShellPasses shell_passes_{};
  std::unique_ptr<ThemeService> theme_{};
  std::unique_ptr<ProjectManager> project_{};
  UiRegistry registry_{};
  ModuleManager module_manager_{};
  std::unique_ptr<EditorShell> shell_{};
  f32 focus_ = 1.0f;
  f32 ui_scale_ = 1.0f;
  std::optional<std::pair<OsBackdrop, ThemePolarity>> system_backdrop_{}; // as last applied
  bool see_through_ = false;
  u32 consecutive_draw_failures_ = 0u;
  f32 light_phase_ = 0.0f;
  bool gave_up_ = false; // so the user was not asked about unsaved changes
  std::optional<Clock::time_point> frame_begun_{};
};

[[nodiscard]] int Fail(const Error &error) {
  std::fprintf(stderr, "%s\n", error.message.c_str());
  return 1;
}

} // namespace

int RunEditor(int argc, const char *const *argv, std::span<const ModuleDesc> modules) {
  auto options = ParseEditorOptions(argc, argv);
  if (!options)
    return Fail(options.error());
  EditorHost editor(std::move(*options), modules);
  if (auto parsed = editor.screenshot.ParseArgs(argc, argv); !parsed)
    return Fail(parsed.error());

  RuntimeHostConfig config;
  config.title = "Mosaic Editor";
  config.width = 1600u;
  config.height = 900u;
  config.window_flags = window::Flags::Borderless | window::Flags::Transparent;
  config.fixed_frame_time = editor.screenshot.Requested();
  config.app_config.app_name = kAppName;
  // Without workers, jobs run where they are submitted, and reading files would stop the UI.
  config.app_config.worker_threads = std::max(std::thread::hardware_concurrency(), 3u) - 1u;

  RuntimeHostCallbacks callbacks;
  callbacks.on_init = [&editor](RuntimeHost &host) { return editor.Init(host); };
  callbacks.on_resize = [&editor](RuntimeHost &host, u32 width, u32 height) {
    editor.Resize(host, width, height);
  };
  callbacks.on_render = [&editor](RuntimeHost &host, const RuntimeFrameState &state) {
    editor.Render(host, state);
  };
  callbacks.on_shutdown = [&editor](RuntimeHost &host) { editor.Shutdown(host); };

  RuntimeHost host;
  // The host exits on either event as soon as it hears of it. Listeners are called in the order
  // they registered, so this one comes before those that Run adds, and can keep an event from them.
  // Run drops all of them when it ends.
  bool asked = false;
  events::Register<events::WindowClosed>(&editor, [&](const events::WindowClosed &event) {
    asked = event.window_id == host.GetWindow().index && !editor.ConfirmClose(host);
    return asked;
  });
  events::Register<events::Quit>(&editor, [&](const events::Quit &) {
    // Follows the closing of the window, which has already asked.
    return std::exchange(asked, false) || !editor.ConfirmClose(host);
  });
  if (auto run = host.Run(config, std::move(callbacks), argc, argv); !run)
    return Fail(run.error());
  return host.ExitCode();
}

} // namespace mosaic::editor
