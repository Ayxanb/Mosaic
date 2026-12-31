#include "modules/editor_rendering/rendering_panels.hpp"

#include <array>
#include <format>
#include <string>

#include <imgui.h>

#include <glm/gtc/type_ptr.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/core/cvar.hpp>

#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_rendering/scene_sun.hpp"

namespace mosaic::editor {

MOSAIC_LOG_CATEGORY(LogRendering, "Rendering", ::mosaic::logging::Priority::Info);

namespace {

constexpr std::array<u32, 3> kShadowResolutions{512u, 1024u, 2048u};
constexpr std::array<const char *, 3> kShadowResolutionNames{"512", "1024", "2048"};
// In the order of gfx_3d::AntiAliasingMode.
constexpr std::array<const char *, 4> kAntiAliasingNames{"Off", "FXAA", "TAA", "MSAA 4x"};

void Report(const VoidResult &result) {
  if (!result) {
    MOSAIC_LOG_WARN(LogRendering, "The sun was not changed: {}", result.error().message);
  }
}

/// Labels on the left, controls that fill the rest.
[[nodiscard]] bool BeginFields(const char *id) {
  if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_NoSavedSettings)) {
    return false;
  }
  ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, 0.42f);
  ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.58f);
  return true;
}

void Field(const char *label, const char *hint = nullptr) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", label);
  if (hint != nullptr) {
    ImGui::SetItemTooltip("%s", hint);
  }
  ImGui::TableNextColumn();
  ImGui::SetNextItemWidth(-FLT_MIN);
}

void Note(const char *text) {
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled("%s", text);
  ImGui::PopTextWrapPos();
}

bool Slider(const char *label, const char *id, f32 &value, f32 low, f32 high, const char *format,
            ImGuiSliderFlags flags = 0) {
  Field(label);
  return ImGui::SliderFloat(id, &value, low, high, format, flags | ImGuiSliderFlags_AlwaysClamp);
}

bool Color(const char *label, const char *id, glm::vec3 &value) {
  Field(label, "Linear color.");
  return ImGui::ColorEdit3(id, glm::value_ptr(value), ImGuiColorEditFlags_Float);
}

void DrawSun(App &app, ViewSettings &view) {
  SceneSun sun = ReadSceneSun(app);
  ImGui::SeparatorText("Sun");
  if (sun.source == SceneSun::Source::Missing) {
    Note("The scene is lit by lamps and has no sun.");
    const CommandRegistry &commands = *app.Query<CommandRegistry>();
    if (const CommandDesc *create = commands.Find("create.sun");
        create != nullptr && ImGui::Button("Add Sun")) {
      Report(create->run(app));
    }
    return;
  }
  Note(sun.source == SceneSun::Source::Entity
           ? std::format("The light '{}' of the scene. Changes can be undone.", sun.name).c_str()
           : "The scene has no light, so the view brings this sun. A sun of the scene's own "
             "replaces it.");
  if (!BeginFields("##sun")) {
    return;
  }
  bool changed = false;
  bool finished = false;
  const auto track = [&](bool edited) {
    changed = edited || changed;
    finished = ImGui::IsItemDeactivatedAfterEdit() || finished;
  };
  track(Slider("Heading", "##azimuth", sun.settings.azimuth_degrees, -180.0f, 180.0f, "%.1f deg"));
  track(Slider("Elevation", "##elevation", sun.settings.elevation_degrees, -90.0f, 90.0f,
               "%.1f deg"));
  track(Color("Color", "##color", sun.settings.color));
  track(Slider("Intensity", "##intensity", sun.settings.intensity, 0.0f, 20.0f, "%.2f",
               ImGuiSliderFlags_Logarithmic));
  ImGui::EndTable();
  if (changed) {
    Report(SetSceneSun(app, sun.settings));
  }
  if (finished) {
    SealSceneSun(app);
  }
  if (sun.source == SceneSun::Source::View) {
    view.environment.sun = sun.settings;
  }
}

} // namespace

VoidResult ApplyEnvironment(App &app, const EnvironmentSettings &environment) {
  auto &view = *app.Query<ViewSettings>();
  view.environment.zenith = environment.zenith;
  view.environment.horizon = environment.horizon;
  view.environment.ground = environment.ground;
  view.environment.hour = environment.hour;
  return SetSceneSun(app, environment.sun);
}

void DrawRenderer(App &app) {
  auto *view = app.Query<ViewSettings>();
  if (view == nullptr) {
    return;
  }
  RenderSettings &render = view->render;
  Note("For lit views. Unlit and wireframe leave these out.");

  ImGui::SeparatorText("Shadows");
  if (BeginFields("##shadows")) {
    Field("Enabled");
    ImGui::Checkbox("##enabled", &render.shadows);
    ImGui::BeginDisabled(!render.shadows);
    Field("Resolution", "Texels along one side of each of the four cascades.");
    int size = 0;
    for (size_t i = 0; i < kShadowResolutions.size(); ++i) {
      if (kShadowResolutions[i] == render.shadow_resolution) {
        size = static_cast<int>(i);
      }
    }
    if (ImGui::Combo("##resolution", &size, kShadowResolutionNames.data(),
                     static_cast<int>(kShadowResolutionNames.size()))) {
      render.shadow_resolution = kShadowResolutions[static_cast<size_t>(size)];
    }
    Slider("Distance", "##distance", render.shadow_distance, 10.0f, 300.0f, "%.0f m");
    ImGui::EndDisabled();
    ImGui::EndTable();
  }

  ImGui::SeparatorText("Ambient occlusion");
  if (BeginFields("##occlusion")) {
    Field("Enabled");
    ImGui::Checkbox("##enabled", &render.ambient_occlusion);
    ImGui::BeginDisabled(!render.ambient_occlusion);
    Slider("Radius", "##radius", render.occlusion_radius, 0.1f, 3.0f, "%.2f m");
    Slider("Strength", "##strength", render.occlusion_strength, 0.0f, 1.0f, "%.2f");
    ImGui::EndDisabled();
    ImGui::EndTable();
  }

  ImGui::SeparatorText("Bloom");
  if (BeginFields("##bloom")) {
    Field("Enabled");
    ImGui::Checkbox("##enabled", &render.bloom);
    ImGui::BeginDisabled(!render.bloom);
    Slider("Intensity", "##intensity", render.bloom_intensity, 0.0f, 0.5f, "%.3f");
    Slider("Threshold", "##threshold", render.bloom_threshold, 0.5f, 5.0f, "%.2f");
    ImGui::EndDisabled();
    ImGui::EndTable();
  }

  ImGui::SeparatorText("Anti-aliasing");
  if (BeginFields("##aa")) {
    Field("Method", "TAA gathers detail over several frames and trails behind what moves.");
    int mode = static_cast<int>(render.anti_aliasing);
    if (ImGui::Combo("##method", &mode, kAntiAliasingNames.data(),
                     static_cast<int>(kAntiAliasingNames.size()))) {
      render.anti_aliasing = static_cast<gfx_3d::AntiAliasingMode>(mode);
    }
    ImGui::EndTable();
  }

  ImGui::Spacing();
  ImGui::BeginDisabled(render == RenderSettings{});
  if (ImGui::Button("Restore Defaults")) {
    render = RenderSettings{};
  }
  ImGui::EndDisabled();
}

void DrawEnvironment(App &app) {
  auto *view = app.Query<ViewSettings>();
  if (view == nullptr) {
    return;
  }
  EnvironmentSettings &environment = view->environment;

  ImGui::SeparatorText("Presets");
  const f32 right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  for (size_t i = 0; i < kEnvironmentPresets.size(); ++i) {
    const EnvironmentPreset &preset = kEnvironmentPresets[i];
    const std::string title(preset.title);
    const f32 width =
        ImGui::CalcTextSize(title.c_str()).x + 2.0f * ImGui::GetStyle().FramePadding.x;
    if (i > 0u && ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) {
      ImGui::SameLine();
    }
    if (ImGui::Button(title.c_str())) {
      Report(ApplyEnvironment(app, preset.Make()));
      SealSceneSun(app);
    }
  }
  if (BeginFields("##time")) {
    f32 hour = environment.hour;
    if (Slider("Time of day", "##hour", hour, 0.0f, 24.0f, "%.1f h")) {
      Report(ApplyEnvironment(app, TimeOfDay(hour)));
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
      SealSceneSun(app);
    }
    ImGui::EndTable();
  }

  DrawSun(app, *view);

  ImGui::SeparatorText("Sky");
  if (BeginFields("##sky")) {
    if (const auto shown = app.Query<cvar::CVarRegistry>()->Find("viewport.sky")) {
      Field("Show", "Draws the sky behind the scene. It lights the scene either way.");
      bool on = shown->AsF64() != 0.0;
      if (ImGui::Checkbox("##show", &on)) {
        if (const VoidResult set = shown->SetF64(on ? 1.0 : 0.0); !set) {
          MOSAIC_LOG_WARN(LogRendering, "The sky was not switched: {}", set.error().message);
        }
      }
    }
    Color("Zenith", "##zenith", environment.zenith);
    Color("Horizon", "##horizon", environment.horizon);
    Color("Ground", "##ground", environment.ground);
    ImGui::EndTable();
  }

  ImGui::SeparatorText("Camera");
  if (BeginFields("##camera")) {
    Slider("Exposure", "##exposure", environment.exposure, 0.05f, 8.0f, "%.2f",
           ImGuiSliderFlags_Logarithmic);
    ImGui::EndTable();
  }

  ImGui::Spacing();
  Note("Sky and exposure belong to the editor's view and are saved with the project. A scene "
       "file holds its lights only.");
}

} // namespace mosaic::editor
