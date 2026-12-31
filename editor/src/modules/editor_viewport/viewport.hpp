#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <imgui.h>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx_2d/renderer_2d_pass.hpp>
#include <mosaic/gfx_2d/scene_2d_assets.hpp>
#include <mosaic/gfx_3d/entity_picking.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>

#include "modules/editor_core/scene_report.hpp"
#include "modules/editor_viewport/editor_camera.hpp"
#include "modules/editor_viewport/gizmo_math.hpp"
#include "modules/editor_viewport/markers.hpp"
#include "modules/editor_viewport/models.hpp"
#include "modules/editor_viewport/overlay_passes.hpp"
#include "modules/editor_viewport/toolbar.hpp"
#include "scene_view/scene_view.hpp"

namespace mosaic {
class App;
class Assets;
} // namespace mosaic

namespace mosaic::cvar {
struct ICVar;
} // namespace mosaic::cvar

namespace mosaic::editor {

class ProjectManager;
class SceneDocument;
class ThemeService;
class UiFrame;
struct GraphicsServices;

/// The 3D view of the edited world, the App resource of the module "editor.viewport". It owns the
/// world's meshes and materials as the GPU knows them, the cameras, and the panel's state, and puts
/// the gfx_3d::MeshAssets that loads what MeshAssetComponents name on the App. Main thread only.
class Viewport {
public:
  static constexpr size_t kViews = 2;

  /// The App must have the editor.core resources, the theme and the graphics services, and they
  /// must outlive the viewport.
  explicit Viewport(App &app);
  Viewport(const Viewport &) = delete;
  Viewport &operator=(const Viewport &) = delete;
  ~Viewport();

  /// Creates the GPU objects. Call once, before anything else.
  [[nodiscard]] VoidResult Initialize();

  /// Where code gives its entities meshes and materials, which they name in a
  /// ecs::RenderMeshRefComponent.
  [[nodiscard]] gfx_3d::GpuScene &Scene() noexcept { return scene_; }

  /// Kept up to date by Update; the module provides it on the App.
  [[nodiscard]] SceneReport &Report() noexcept { return report_; }

  /// Brings the scene up to date with the world. Call once per frame, before BeginFrame.
  void Update(f32 delta_seconds);
  /// The panel, inside its window.
  void Draw(UiFrame &frame);

  [[nodiscard]] GizmoSettings &Gizmo() noexcept { return gizmo_; }
  /// Whether the fly keys are in use.
  [[nodiscard]] bool IsFlying() const noexcept {
    return drag_.kind == DragKind::Fly || drag_.kind == DragKind::Free;
  }
  /// Whether toggleable free camera mode is active (or queued for the next frame).
  [[nodiscard]] bool IsFreeCamera() const noexcept {
    return drag_.kind == DragKind::Free || pending_free_;
  }
  void SetFreeCamera(bool enabled) noexcept;
  [[nodiscard]] bool IsSplit() const noexcept { return split_; }
  void SetSplit(bool split) noexcept;
  [[nodiscard]] bool UseGameCamera() const noexcept { return use_game_camera_; }
  void SetUseGameCamera(bool enabled) noexcept { use_game_camera_ = enabled; }
  /// Moves the camera of the active view so that the selection fills it.
  void FocusSelection();
  /// The focus point of the active view, where new entities appear.
  [[nodiscard]] glm::vec3 FocusPoint() const noexcept;

  [[nodiscard]] EditorCamera &Camera(size_t view) noexcept { return views_[view]->camera; }
  [[nodiscard]] ShadingMode &Shading(size_t view) noexcept { return views_[view]->shading; }
  /// Whether a view holds a renderer, which one that has not been shown for a while does not.
  [[nodiscard]] bool HoldsPipeline(size_t view) const noexcept {
    return views_[view]->scene_view.HasPipeline();
  }
  /// Where the picture of a view was drawn in the last frame.
  [[nodiscard]] ScreenRect PictureArea(size_t view) const noexcept { return views_[view]->area; }

private:
  struct View {
    View(const SceneViewShared &shared, size_t index);

    SceneView scene_view;
    EditorCamera camera;
    ShadingMode shading = ShadingMode::Lit;
    ScreenRect area{};
    ScreenRect pill{};
    ScreenRect cube{};
    f32 still_seconds = 0.0f; ///< Since the pointer last moved over the picture.
    u32 active_w = 0u;
    u32 active_h = 0u;
    u32 pending_w = 0u;
    u32 pending_h = 0u;
    f32 resize_stable_seconds = 0.0f;
  };

  enum class DragKind : u8 { None, Click, Fly, Free, Orbit, Pan, Divider };

  struct Drag {
    DragKind kind = DragKind::None;
    size_t view = 0;
    glm::vec3 pivot{0.0f}; ///< Of an orbit.
  };

  struct GizmoDrag {
    size_t view = 0;
    glm::mat4 start{1.0f};
    glm::mat4 current{1.0f};
    std::vector<DragEntity> entities{};
    bool changed = false;     ///< Has a step on the undo stack.
    size_t undo_position = 0; ///< With that step on top.
  };

  [[nodiscard]] EditContext Context() const;
  [[nodiscard]] bool IconsShown() const;
  [[nodiscard]] size_t ViewCount() const noexcept { return split_ ? kViews : 1u; }
  void SwitchScene();
  /// Reloads changed files, makes what dropped files turned into, and loads what the world names.
  void LoadAssets();
  void ReportFailures();
  void DropTarget(size_t index);
  void Drop(size_t index, std::string_view path, ImVec2 mouse);
  void CreateModel(const ModelRead &read);
  void SubmitScene();
  /// Keeps the image-based lighting in step with the environment settings and the sun.
  void UpdateSky(f32 delta_seconds);
  /// Null while no module provides any.
  [[nodiscard]] const ViewSettings *Settings() const;
  void UpdateReport(f32 delta_seconds);
  /// Tells the game where it is shown and steps its UI.
  void StepGame();
  /// Creates what draws the game's 2D and UI components; false when that has failed.
  [[nodiscard]] bool PrepareGameUi();
  void Layout(const ScreenRect &panel, f32 gap);
  void MoveDivider(const ScreenRect &panel, f32 gap);
  void Navigate(size_t index, f32 delta_seconds);
  void BeginDrag(DragKind kind, size_t index);
  void EndDrag();
  void ViewCube(size_t index, f32 scale);
  /// Returns whether it moved an entity.
  [[nodiscard]] bool Manipulate(size_t index, const ThemeTokens &theme, f32 scale);
  void EndGizmoDrag(bool cancel);
  void Pick(size_t index, ImVec2 mouse, f32 scale);
  [[nodiscard]] bool UsingGameCamera(size_t index) const noexcept;
  void DrawOverlays(ImDrawList &draw_list, size_t index, const ThemeTokens &theme, f32 scale);
  void DrawPicture(UiFrame &frame, size_t index, const ThemeTokens &theme, f32 scale, bool tabs);
  void Render(UiFrame &frame, size_t index, const ThemeTokens &theme, f32 scale);
  void DrawHelp(const ScreenRect &area, const ThemeTokens &theme, f32 scale) const;
  void DrawFreeCameraBanner(const ScreenRect &area, const ThemeTokens &theme, f32 scale) const;
  /// The box around the selected entities and their meshes, as its center and radius.
  [[nodiscard]] std::optional<std::pair<glm::vec3, f32>> SelectionBounds() const;

  App &app_;
  SceneDocument &document_;
  EntityDirectory &directory_;
  SelectionService &selection_;
  UndoStack &undo_;
  const serialize::TypeRegistry &registry_;
  ThemeService &theme_;
  GraphicsServices &graphics_;
  ProjectManager &projects_;
  gfx_3d::MeshAssets *meshes_ = nullptr; ///< On the App, removed before the viewport.
  ModelReads reads_{};
  std::set<std::string, std::less<>> reported_{}; ///< Files whose failure has been shown.
  u64 change_count_ = 0u;
  std::shared_ptr<cvar::ICVar> icons_{}; ///< viewport.icons
  std::shared_ptr<cvar::ICVar> sky_{};   ///< viewport.sky

  const SceneViewShared *shared_ref_ = nullptr;
  std::unique_ptr<SceneViewShared> owned_shared_{};
  std::unique_ptr<OverlayPasses> passes_{};
  gfx_3d::GpuScene scene_{};
  gfx_3d::EntityPicker picker_{};
  std::vector<gfx_3d::GpuLight> lights_{};
  gfx_3d::DirectionalSunDesc sun_{};
  /// Invalid while the sky that the views share is the right one.
  gfx::ProceduralIblResources sky_light_{};
  gfx::ProceduralSkyIblDesc sky_built_{};  ///< What sky_light_ shows.
  gfx::ProceduralSkyIblDesc sky_wanted_{}; ///< Built once it stops changing.
  f32 sky_stable_seconds_ = 0.0f;
  std::array<std::unique_ptr<View>, kViews> views_{};
  std::array<gfx::GraphHandle, kViews> pictures_{};

  bool split_ = false;
  f32 split_ratio_ = 0.5f;
  size_t active_ = 0;
  f32 fly_speed_ = 8.0f; ///< World units a second.
  GizmoSettings gizmo_{};
  Drag drag_{};
  std::optional<GizmoDrag> gizmo_drag_{};

  SceneReport report_{};
  f32 report_age_ = 1.0f; ///< Since the memory was measured; the first Update measures it.
  u64 generation_ = 0u;
  u64 world_revision_ = 0u;
  PlayMode last_play_ = PlayMode::Editing;
  bool use_game_camera_ = true;
  bool game_camera_active_ = false;
  bool game_mouse_ = false;    ///< Reached the game when the panel was drawn last.
  bool game_keyboard_ = false; ///< The same.
  bool game_ui_failed_ = false;
  gfx_2d::Renderer2DPass game_ui_{};
  std::optional<gfx_2d::Scene2DAssets> game_assets_{};
  bool pending_free_ = false;
  // Far from the step counts that a playing scene's own transform system uses on the same world.
  u64 transform_frame_ = u64{1} << 62u;
  std::string path_{};
  /// Camera poses by scene file, for the run of the program.
  std::unordered_map<std::string, std::array<EditorCamera, kViews>> poses_{};
};

} // namespace mosaic::editor
