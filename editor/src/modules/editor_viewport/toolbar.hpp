#pragma once

#include <imgui.h>

#include <mosaic/base/defines.hpp>

#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_theme/theme_tokens.hpp"
#include "scene_view/scene_view.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::cvar {
struct ICVar;
} // namespace mosaic::cvar

namespace mosaic::editor {

class CommandRegistry;

enum class GizmoMode : u8 { Translate, Rotate, Scale };

/// What the gizmo of all viewports does.
struct GizmoSettings {
  GizmoMode mode = GizmoMode::Translate;
  bool local = false; ///< The entity's axes rather than the world's. Scaling always uses them.
  bool snap = false;
};

/// A screen rectangle in UI units; empty by default, which holds no point.
struct ScreenRect {
  ImVec2 min{};
  ImVec2 max{};

  [[nodiscard]] bool Contains(ImVec2 point) const noexcept {
    return point.x >= min.x && point.y >= min.y && point.x < max.x && point.y < max.y;
  }
  [[nodiscard]] f32 Width() const noexcept { return max.x - min.x; }
  [[nodiscard]] f32 Height() const noexcept { return max.y - min.y; }
};

/// What the pill of every picture shows and changes. The variables hold a bool.
struct ToolbarContext {
  const ThemeTokens &theme;
  const SceneViewShared &shared;
  const CommandRegistry &commands; ///< For the shortcuts in its tooltips.
  GizmoSettings &gizmo;
  cvar::ICVar &sky;
  cvar::ICVar &icons;
  bool free_camera = false;
  bool *toggle_free_camera = nullptr;
};

/// The pill of one picture: gizmo mode, space, snapping and how the picture shows the scene. Its
/// bottom is centered on `bottom_center`, at `opacity`. Returns the area it takes, empty when it is
/// faded out. Ids are scoped by the caller's ImGui id stack.
[[nodiscard]] ScreenRect DrawToolbar(const ToolbarContext &context, ImVec2 bottom_center,
                                     f32 opacity, f32 scale, ShadingMode &shading);

/// The pill of a scene that plays: pause, single step and stop, which run the commands play.pause,
/// play.step and play.stop. Its top is centered on `top_center`. Returns the area it takes, empty
/// when there are no such commands.
[[nodiscard]] ScreenRect DrawPlayBar(App &app, const CommandRegistry &commands,
                                     const ThemeTokens &theme, PlayMode play, ImVec2 top_center,
                                     f32 scale);

} // namespace mosaic::editor
