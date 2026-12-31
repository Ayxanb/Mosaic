#include <array>

#include <mosaic/ai/module.hpp>
#include <mosaic/animation/module.hpp>
#include <mosaic/audio/module.hpp>
#include <mosaic/input/module.hpp>
#include <mosaic/physics/module.hpp>
#include <mosaic/ui/module.hpp>

#include "host/editor_host.hpp"
#include "modules/editor_ai_debug/ai_debug_module.hpp"
#include "modules/editor_anim_graph/anim_graph_module.hpp"
#include "modules/editor_assets/assets_module.hpp"
#include "modules/editor_code/code_module.hpp"
#include "modules/editor_console/console_module.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_inspector/inspector_module.hpp"
#include "modules/editor_material/material_module.hpp"
#include "modules/editor_outliner/outliner_module.hpp"
#include "modules/editor_play/play_module.hpp"
#include "modules/editor_profiler/profiler_module.hpp"
#include "modules/editor_rendering/rendering_module.hpp"
#include "modules/editor_statistics/statistics_module.hpp"
#include "modules/editor_theme_studio/theme_studio_module.hpp"
#include "modules/editor_viewport/viewport_module.hpp"

int main(int argc, char **argv) {
  // The engine's modules bring the component types of scenes, and systems that run in play mode.
  const std::array modules{mosaic::editor::EditorCoreModule(),
                           mosaic::animation::MakeAnimationModuleDesc(),
                           mosaic::ai::MakeAiModuleDesc(),
                           mosaic::physics::MakePhysicsModuleDesc(),
                           mosaic::audio::MakeAudioModuleDesc(false),
                           mosaic::input::MakeInputModuleDesc(),
                           mosaic::ui::MakeUiModuleDesc(),
                           mosaic::editor::EditorPlayModule(),
                           mosaic::editor::EditorViewportModule(),
                           mosaic::editor::EditorOutlinerModule(),
                           mosaic::editor::EditorInspectorModule(),
                           mosaic::editor::EditorAssetsModule(),
                           mosaic::editor::EditorProfilerModule(),
                           mosaic::editor::EditorStatisticsModule(),
                           mosaic::editor::EditorRenderingModule(),
                           mosaic::editor::EditorAnimGraphModule(),
                           mosaic::editor::EditorMaterialModule(),
                           mosaic::editor::EditorAiDebugModule(),
                           mosaic::editor::EditorConsoleModule(),
                           mosaic::editor::EditorThemeStudioModule(),
                           mosaic::editor::EditorCodeModule()};
  return mosaic::editor::RunEditor(argc, argv, modules);
}
