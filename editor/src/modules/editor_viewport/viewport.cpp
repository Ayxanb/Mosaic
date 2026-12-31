#include "modules/editor_viewport/viewport.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

#include <IconsLucide.h>
#include <imgui_internal.h>

#include <ImGuizmo.h>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/matrix.hpp>
#include <glm/trigonometric.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/ui/app_view.hpp>
#include <mosaic/ecs/transforms.hpp>

#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/asset_list.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

MOSAIC_LOG_CATEGORY(LogViewport, "Viewport", ::mosaic::logging::Priority::Info);

namespace {

constexpr f32 kLookRadiansPerPixel = 0.004f;
constexpr f32 kOrbitRadiansPerPixel = 0.008f;
constexpr f32 kClickSlackPixels = 4.0f;
constexpr f32 kMarkerHitPixels = 12.0f;
constexpr f32 kPillSeconds = 2.0f;
constexpr f32 kPillFadeSeconds = 0.3f;
constexpr f32 kCubeSize = 80.0f;
constexpr f32 kGizmoAxisPixels = 90.0f;
constexpr f32 kOutlinePixels = 2.0f;
constexpr f32 kMoveSnap = 0.5f;  // world units
constexpr f32 kTurnSnap = 15.0f; // degrees
constexpr f32 kScaleSnap = 0.1f;
const glm::vec4 kGridOnLight{0.13f, 0.14f, 0.17f, 0.55f};
const glm::vec4 kGridOnDark{0.62f, 0.65f, 0.72f, 0.45f};
// The lines of a wireframe have one gray, so what is behind them does not follow the theme.
const BackgroundStyle kWireframeBackground{{0.13f, 0.14f, 0.18f}, {0.08f, 0.09f, 0.12f}};

[[nodiscard]] EditorCamera DefaultCamera(size_t view) {
  if (view == 0) {
    return EditorCamera({0.0f, 0.5f, 0.0f}, glm::radians(35.0f), glm::radians(-25.0f), 10.0f);
  }
  // From above, with -Z up the picture.
  return EditorCamera(glm::vec3(0.0f), 0.0f, glm::radians(-90.0f), 14.0f);
}

[[nodiscard]] BackgroundStyle Background(const ThemeTokens &theme, ShadingMode shading) {
  const ThemeGradient &gradient = theme.backdrop.gradient;
  if (shading == ShadingMode::Wireframe || gradient.count < 2u) {
    return kWireframeBackground;
  }
  return {glm::vec3(gradient.stops[1]), glm::vec3(gradient.stops[0])};
}

/// About the linear color that the tone mapping of the picture turns into `color`. The edges of
/// meshes blend with it.
[[nodiscard]] glm::vec3 BeforeToneMapping(const glm::vec3 &color) {
  const glm::vec3 linear = glm::pow(color, glm::vec3(2.2f));
  return glm::min(0.85f * linear / (1.0f - glm::min(linear, 0.9f)), glm::vec3(1.0f));
}

[[nodiscard]] const gfx_3d::GpuMesh *MeshOf(const ecs::World &world, ecs::Entity entity,
                                            const gfx_3d::GpuScene &scene) {
  const auto *reference = world.TryGetConst<ecs::RenderMeshRefComponent>(entity);
  return reference != nullptr && reference->visible ? scene.GetMesh(reference->mesh) : nullptr;
}

[[nodiscard]] ImGuizmo::OPERATION Operation(GizmoMode mode) {
  switch (mode) {
  case GizmoMode::Rotate:
    return ImGuizmo::ROTATE;
  case GizmoMode::Scale:
    return ImGuizmo::SCALE;
  case GizmoMode::Translate:
    break;
  }
  return ImGuizmo::TRANSLATE;
}

void StyleGizmo(const ThemeTokens &theme, f32 scale) {
  const auto tint = [](glm::vec4 color, f32 alpha) {
    color.a = alpha;
    return ToImVec4(color);
  };
  ImGuizmo::Style &style = ImGuizmo::GetStyle();
  const std::array<glm::vec4, 3> axes{theme.colors.axis_x, theme.colors.axis_y,
                                      theme.colors.axis_z};
  for (size_t i = 0; i < axes.size(); ++i) {
    style.Colors[ImGuizmo::DIRECTION_X + i] = tint(axes[i], 1.0f);
    style.Colors[ImGuizmo::PLANE_X + i] = tint(axes[i], 0.45f);
  }
  style.Colors[ImGuizmo::SELECTION] = tint(theme.colors.warning, 0.95f);
  style.Colors[ImGuizmo::ROTATION_USING_BORDER] = tint(theme.colors.warning, 1.0f);
  style.Colors[ImGuizmo::ROTATION_USING_FILL] = tint(theme.colors.warning, 0.35f);
  style.TranslationLineThickness = 3.0f * scale;
  style.TranslationLineArrowSize = 7.0f * scale;
  style.RotationLineThickness = 2.5f * scale;
  style.RotationOuterLineThickness = 2.5f * scale;
  style.ScaleLineThickness = 3.0f * scale;
  style.ScaleLineCircleSize = 6.0f * scale;
  style.CenterCircleSize = 5.0f * scale;
}

// ImGuizmo lightens each channel of a cube face by setting its highest bit, so these are the low
// bits of soft red, green and blue.
void StyleViewCube() {
  ImGuizmo::Style &style = ImGuizmo::GetStyle();
  style.Colors[ImGuizmo::DIRECTION_X] = ImColor(0x58, 0x0c, 0x14);
  style.Colors[ImGuizmo::DIRECTION_Y] = ImColor(0x10, 0x48, 0x1c);
  style.Colors[ImGuizmo::DIRECTION_Z] = ImColor(0x0c, 0x28, 0x60);
}

} // namespace

Viewport::View::View(const SceneViewShared &shared, size_t index)
    : scene_view(shared, std::format("Viewport{}/", index)), camera(DefaultCamera(index)) {}

Viewport::Viewport(App &app)
    : app_(app), document_(*app.Query<SceneDocument>()), directory_(*app.Query<EntityDirectory>()),
      selection_(*app.Query<SelectionService>()), undo_(*app.Query<UndoStack>()),
      registry_(*app.Query<serialize::TypeRegistry>()), theme_(*app.Query<ThemeService>()),
      graphics_(*app.Query<GraphicsServices>()), projects_(*app.Query<ProjectManager>()) {}

Viewport::~Viewport() {
  if (drag_.kind != DragKind::None) {
    input::SetCursorLocked(false);
  }
  projects_.RemoveBeforeRemount(this);
  reads_.Cancel();
  gfx::DestroyProceduralIbl(graphics_.device, sky_light_);
  scene_.DestroyAll(graphics_.device);
}

VoidResult Viewport::Initialize() {
  const Assets &assets = app_.Query<EditorContent>()->assets;
  if (const auto *shared = app_.Query<SceneViewShared>()) {
    shared_ref_ = shared;
  } else {
    MOSAIC_TRY_ASSIGN(owned_shared_,
                      SceneViewShared::Create(graphics_.device, assets, graphics_.reloader));
    shared_ref_ = owned_shared_.get();
  }
  MOSAIC_TRY_ASSIGN(passes_, OverlayPasses::Create(graphics_.device, assets, graphics_.reloader));
  for (size_t i = 0; i < kViews; ++i) {
    views_[i] = std::make_unique<View>(*shared_ref_, i);
  }
  icons_ = app_.Query<cvar::CVarRegistry>()->Find("viewport.icons");
  sky_ = app_.Query<cvar::CVarRegistry>()->Find("viewport.sky");
  if (!icons_ || !sky_) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "The viewport's variables are not registered"});
  }
  generation_ = document_.Generation();
  MOSAIC_TRY_ASSIGN(gfx_3d::MeshAssets meshes,
                    gfx_3d::MeshAssets::Create(graphics_.device, scene_, projects_.Content()));
  MOSAIC_TRY_ASSIGN(meshes_, app_.EmplaceResource<gfx_3d::MeshAssets>(std::move(meshes)));
  // Both read the project's content on worker threads.
  projects_.AddBeforeRemount(this, [this] {
    reads_.Cancel();
    // Gone already when the module is being removed.
    if (auto *loaded = app_.Query<gfx_3d::MeshAssets>()) {
      loaded->Clear();
    }
    if (game_assets_) {
      game_assets_->Clear();
    }
    reported_.clear();
  });
  return {};
}

EditContext Viewport::Context() const { return {document_, directory_, selection_, registry_}; }

bool Viewport::IconsShown() const { return icons_->AsF64() != 0.0; }

void Viewport::SetSplit(bool split) noexcept {
  split_ = split;
  if (!split_) {
    active_ = 0;
  }
}

glm::vec3 Viewport::FocusPoint() const noexcept { return views_[active_]->camera.FocusPoint(); }

void Viewport::SetFreeCamera(bool enabled) noexcept {
  if (enabled) {
    if (drag_.kind == DragKind::Free || UsingGameCamera(active_)) {
      return;
    }
    EndGizmoDrag(false);
    EndDrag();
    pending_free_ = true;
    return;
  }
  pending_free_ = false;
  if (drag_.kind == DragKind::Free) {
    EndDrag();
  }
}

void Viewport::Update(f32 delta_seconds) {
  // A drag cannot go on while the panel is not drawn.
  const bool drawn = std::any_of(pictures_.begin(), pictures_.end(),
                                 [](gfx::GraphHandle picture) { return picture.IsValid(); });
  pictures_ = {};
  if (!drawn) {
    game_mouse_ = false;
    game_keyboard_ = false;
    pending_free_ = false;
    EndDrag();
    EndGizmoDrag(false);
  }
  const PlayMode play = document_.Play();
  if (last_play_ == PlayMode::Editing && play != PlayMode::Editing) {
    use_game_camera_ = true;
  }
  if (last_play_ != PlayMode::Editing && play == PlayMode::Editing) {
    meshes_->Unload(document_.World());
  }
  last_play_ = play;
  if (document_.WorldRevision() != world_revision_) {
    world_revision_ = document_.WorldRevision();
    EndGizmoDrag(false);
    picker_ = {};
  }
  if (document_.Generation() != generation_) {
    SwitchScene();
  }
  path_ = document_.Path();
  LoadAssets();
  StepGame();
  SubmitScene();
  UpdateSky(delta_seconds);
  UpdateReport(delta_seconds);
  for (const auto &view : views_) {
    view->scene_view.Age(delta_seconds);
  }
}

void Viewport::LoadAssets() {
  if (const auto *list = app_.Query<AssetList>();
      list != nullptr && list->change_count != change_count_) {
    change_count_ = list->change_count;
    const bool wildcard =
        std::ranges::find(list->changed, std::string_view("*")) != list->changed.end();
    if (wildcard) {
      meshes_->Clear();
      if (game_assets_) {
        game_assets_->Clear();
      }
      for (const std::string &path : reported_) {
        if (auto *notices = app_.Query<Notifications>()) {
          notices->Dismiss("load:" + path);
        }
      }
      reported_.clear();
    } else {
      for (const std::string &path : list->changed) {
        meshes_->Reload(path);
        if (game_assets_) {
          game_assets_->Reload(path);
        }
        if (reported_.erase(path) != 0u) {
          if (auto *notices = app_.Query<Notifications>()) {
            notices->Dismiss("load:" + path);
          }
        }
      }
    }
  }
  for (const ModelRead &read : reads_.Take()) {
    // Of no use once the world it was dropped into is gone.
    if (read.world_revision == document_.WorldRevision()) {
      CreateModel(read);
    }
  }
  // What was loading before this Update may have failed in it.
  const bool loading = meshes_->PendingCount() > 0u;
  if (VoidResult updated = meshes_->Update(document_.World()); !updated) {
    MOSAIC_LOG_WARN(LogViewport, "Meshes were not updated: {}", updated.error().message);
  }
  if (loading) {
    ReportFailures();
  }
}

void Viewport::StepGame() {
  if (game_assets_) {
    if (VoidResult updated = game_assets_->Update(); !updated) {
      MOSAIC_LOG_WARN(LogViewport, "The game's images were not updated: {}",
                      updated.error().message);
    }
  }
  auto *game = app_.Query<ui::AppView>();
  // A paused game keeps the picture that it has.
  if (game == nullptr || document_.Play() == PlayMode::Paused) {
    return;
  }
  ui::AppViewInput input{};
  const View &view = *views_[0];
  if (document_.Play() == PlayMode::Playing && use_game_camera_ && view.area.Width() > 0.0f &&
      view.area.Height() > 0.0f) {
    // The picture is scaled for a moment while its panel is resized.
    input.size_px = {static_cast<f32>(view.active_w), static_cast<f32>(view.active_h)};
    i32 x = 0;
    i32 y = 0;
    input::GetMousePosition(&x, &y);
    input.mouse_px =
        glm::vec2(static_cast<f32>(x) - view.area.min.x, static_cast<f32>(y) - view.area.min.y) *
        input.size_px / glm::vec2(view.area.Width(), view.area.Height());
    input.mouse = game_mouse_;
    input.keyboard = game_keyboard_;
  }
  ui::StepAppView(document_.World(), *game, input);
}

bool Viewport::PrepareGameUi() {
  if (game_ui_.IsValid() && game_assets_) {
    return true;
  }
  if (game_ui_failed_) {
    return false;
  }
  const auto create = [this]() -> VoidResult {
    // The picture holds sRGB-encoded color without saying so in its format.
    MOSAIC_TRY_ASSIGN(game_ui_,
                      gfx_2d::Renderer2DPass::Create(
                          graphics_.device, app_.Query<EditorContent>()->assets,
                          {.target_format = rhi::Format::R8G8B8A8_UNORM, .encode_srgb = true}));
    MOSAIC_TRY_ASSIGN(gfx_2d::Scene2DAssets loader,
                      gfx_2d::Scene2DAssets::Create(graphics_.device, projects_.Content()));
    game_assets_.emplace(std::move(loader));
    return {};
  };
  if (const VoidResult created = create(); !created) {
    game_ui_failed_ = true;
    MOSAIC_LOG_ERROR(LogViewport, "The game's UI cannot be drawn: {}", created.error().message);
    return false;
  }
  return true;
}

void Viewport::ReportFailures() {
  auto *notices = app_.Query<Notifications>();
  const auto report = [&](const std::string &path) {
    if (path.empty() || reported_.contains(path)) {
      return;
    }
    if (const Error *error = meshes_->LoadError(path)) {
      reported_.insert(path);
      if (notices != nullptr) {
        notices->Post("load:" + path, NoticeLevel::Error, "'" + path + "' did not load",
                      error->message);
      }
    }
  };
  for (auto [entity, component] : document_.World().View<const ecs::MeshAssetComponent>()) {
    report(component.mesh.path);
    report(component.material.path);
  }
}

void Viewport::CreateModel(const ModelRead &read) {
  auto *notices = app_.Query<Notifications>();
  if (!read.parts) {
    if (notices != nullptr) {
      notices->Post("load:" + read.path, NoticeLevel::Error, "'" + read.path + "' did not load",
                    read.parts.error().message);
    }
    return;
  }
  auto command = MakeModel(Context(), read.path, *read.parts, read.position);
  VoidResult created =
      command ? undo_.Execute(std::move(*command)) : VoidResult(std::unexpected(command.error()));
  undo_.Seal();
  if (!created) {
    MOSAIC_LOG_WARN(LogViewport, "'{}' was not added: {}", read.path, created.error().message);
  }
}

void Viewport::DropTarget(size_t index) {
  const View &view = *views_[index];
  ImGui::PushID(static_cast<int>(index));
  if (ImGui::BeginDragDropTargetCustom(ImRect(view.area.min, view.area.max),
                                       ImGui::GetID("##viewport_drop"))) {
    if (const ImGuiPayload *peeked = ImGui::GetDragDropPayload();
        peeked != nullptr && peeked->IsDataType(kAssetPayload)) {
      const AssetKind kind = KindOfPath(static_cast<const char *>(peeked->Data));
      if (kind != AssetKind::Mesh && kind != AssetKind::Material) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
      } else if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(kAssetPayload)) {
        Drop(index, static_cast<const char *>(payload->Data), ImGui::GetIO().MousePos);
      }
    }
    ImGui::EndDragDropTarget();
  }
  ImGui::PopID();
}

void Viewport::Drop(size_t index, std::string_view path, ImVec2 mouse) {
  const View &view = *views_[index];
  const glm::vec2 size(view.area.Width(), view.area.Height());
  const glm::vec2 uv = glm::vec2(mouse.x - view.area.min.x, mouse.y - view.area.min.y) / size;
  ecs::World &world = document_.World();
  picker_.Rebuild(world, scene_);
  const auto hit = picker_.Pick(uv, view.camera.Desc(size.x / size.y));
  active_ = index;
  if (KindOfPath(path) == AssetKind::Mesh) {
    std::optional<glm::vec3> on_mesh;
    if (hit) {
      on_mesh = hit->world_pos;
    }
    reads_.Start(projects_.Content(), std::string(path),
                 DropPoint(view.camera, uv, size.x / size.y, on_mesh), document_.WorldRevision());
    return;
  }
  if (!hit || !world.Has<ecs::MeshAssetComponent>(hit->entity)) {
    if (auto *notices = app_.Query<Notifications>()) {
      notices->Post("material.drop", NoticeLevel::Info, "Drop a material onto a mesh",
                    "The object needs a Mesh component.");
    }
    return;
  }
  VoidResult assigned = AssignMaterial(Context(), undo_, directory_.IdOf(hit->entity), path);
  if (!assigned) {
    MOSAIC_LOG_WARN(LogViewport, "The material was not assigned: {}", assigned.error().message);
  }
}

void Viewport::SwitchScene() {
  if (!path_.empty()) {
    poses_.insert_or_assign(path_, std::array{views_[0]->camera, views_[1]->camera});
  }
  generation_ = document_.Generation();
  meshes_->Unload(document_.World());
  const auto saved = poses_.find(document_.Path());
  for (size_t i = 0; i < kViews; ++i) {
    views_[i]->camera = saved != poses_.end() ? saved->second[i] : DefaultCamera(i);
  }
}

void Viewport::SubmitScene() {
  ecs::World &world = document_.World();
  world::UpdateTransforms(world, ++transform_frame_, false);
  gfx_3d::EcsRenderSync::SubmitRenderables(world, scene_);

  // A scene without any light gets a default sun, so that a new scene is not black.
  const ViewSettings *const settings = Settings();
  const SunSettings fallback = settings != nullptr ? settings->environment.sun : SunSettings{};
  sun_ = {.direction = SunDirection(fallback.azimuth_degrees, fallback.elevation_degrees),
          .color = fallback.color,
          .intensity = fallback.intensity};
  for ([[maybe_unused]] auto [entity, light] : world.View<const ecs::LightComponent>()) {
    sun_.intensity = 0.0f;
    break;
  }
  gfx_3d::EcsRenderSync::ExtractLightsAndSun(world, lights_, sun_);
}

void Viewport::Layout(const ScreenRect &panel, f32 gap) {
  if (!split_) {
    views_[0]->area = panel;
    return;
  }
  const f32 left = std::round((panel.Width() - gap) * split_ratio_);
  views_[0]->area = {panel.min, {panel.min.x + left, panel.max.y}};
  views_[1]->area = {{panel.min.x + left + gap, panel.min.y}, panel.max};
}

void Viewport::MoveDivider(const ScreenRect &panel, f32 gap) {
  if (!split_) {
    return;
  }
  const ImGuiIO &io = ImGui::GetIO();
  const ScreenRect divider{{views_[0]->area.max.x - 2.0f, panel.min.y},
                           {views_[1]->area.min.x + 2.0f, panel.max.y}};
  const bool hovered =
      drag_.kind == DragKind::None && ImGui::IsWindowHovered() && divider.Contains(io.MousePos);
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    BeginDrag(DragKind::Divider, 0);
  }
  if (drag_.kind == DragKind::Divider) {
    if (io.MouseDown[ImGuiMouseButton_Left]) {
      const f32 room = std::max(panel.Width() - gap, 1.0f);
      split_ratio_ = std::clamp((io.MousePos.x - panel.min.x - 0.5f * gap) / room, 0.15f, 0.85f);
    } else {
      EndDrag();
    }
  }
  if (hovered || drag_.kind == DragKind::Divider) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
  }
}

void Viewport::BeginDrag(DragKind kind, size_t index) {
  drag_ = {kind, index};
  if (kind == DragKind::Click) {
    return;
  }
  // Held so that nothing under the pointer reacts while it moves.
  ImGui::SetActiveID(ImGui::GetID("##viewport_drag"), ImGui::GetCurrentWindow());
  if (kind == DragKind::Divider) {
    return;
  }
  if (kind == DragKind::Orbit) {
    const auto bounds = SelectionBounds();
    drag_.pivot = bounds ? bounds->first : views_[index]->camera.FocusPoint();
  }
  input::SetCursorLocked(true);
}

void Viewport::EndDrag() {
  if (drag_.kind == DragKind::None) {
    return;
  }
  if (drag_.kind != DragKind::Click) {
    ImGui::ClearActiveID();
    if (drag_.kind != DragKind::Divider) {
      input::SetCursorLocked(false);
    }
  }
  drag_ = {};
}

void Viewport::Navigate(size_t index, f32 delta_seconds) {
  View &view = *views_[index];
  const ImGuiIO &io = ImGui::GetIO();
  const ImVec2 mouse = io.MousePos;
  const bool hovered = ImGui::IsWindowHovered() && view.area.Contains(mouse) &&
                       !view.pill.Contains(mouse) && !view.cube.Contains(mouse);
  const bool moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
  view.still_seconds = (moved && view.area.Contains(mouse)) || view.pill.Contains(mouse)
                           ? 0.0f
                           : view.still_seconds + delta_seconds;

  // While the cursor is locked, ImGui's pointer rests and only the SDK knows how the mouse moves.
  glm::vec2 delta(io.MouseDelta.x, io.MouseDelta.y);
  if (input::IsCursorLocked()) {
    input::GetMouseDeltaF(&delta.x, &delta.y);
  }

  const auto fly_velocity = [&](View &v, const glm::vec2 &look_delta) {
    v.camera.Look(-look_delta.x * kLookRadiansPerPixel, -look_delta.y * kLookRadiansPerPixel);
    fly_speed_ = std::clamp(fly_speed_ * std::pow(1.2f, io.MouseWheel), 0.5f, 200.0f);
    const FlyInput input{
        .forward = ImGui::IsKeyDown(ImGuiKey_W),
        .backward = ImGui::IsKeyDown(ImGuiKey_S),
        .right = ImGui::IsKeyDown(ImGuiKey_D),
        .left = ImGui::IsKeyDown(ImGuiKey_A),
        .up = ImGui::IsKeyDown(ImGuiKey_Space),
        .down = io.KeyShift || ImGui::IsKeyDown(ImGuiKey_LeftShift) ||
                ImGui::IsKeyDown(ImGuiKey_RightShift),
        .speed = fly_speed_,
    };
    return FlyVelocity(v.camera, input);
  };

  if (pending_free_ && index == active_) {
    pending_free_ = false;
    ImGui::SetWindowFocus();
    BeginDrag(DragKind::Free, index);
    // Skip look delta on entry frame so the camera does not jump.
    view.camera.Update(delta_seconds, glm::vec3(0.0f));
    if (ReducedMotion())
      view.camera.Arrive();
    return;
  }

  if (drag_.kind == DragKind::None && hovered) {
    std::optional<DragKind> started;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
      started = DragKind::Fly;
    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
      started = DragKind::Pan;
    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
               (io.KeyCtrl || !ImGuizmo::IsOver())) {
      started = io.KeyAlt ? DragKind::Orbit : DragKind::Click;
    }
    if (started) {
      active_ = index;
      BeginDrag(*started, index);
    }
  }
  if (hovered && !IsFlying() && io.MouseWheel != 0.0f) {
    view.camera.Dolly(io.MouseWheel);
  }

  glm::vec3 velocity(0.0f);
  if (drag_.view == index && drag_.kind != DragKind::None) {
    if (drag_.kind != DragKind::Click && drag_.kind != DragKind::Divider) {
      ImGui::KeepAliveID(ImGui::GetID("##viewport_drag"));
    }
    switch (drag_.kind) {
    case DragKind::Fly: {
      if (!io.MouseDown[ImGuiMouseButton_Right]) {
        EndDrag();
        break;
      }
      velocity = fly_velocity(view, delta);
      break;
    }
    case DragKind::Free: {
      if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || io.AppFocusLost || io.WantTextInput ||
          ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        EndDrag();
        break;
      }
      velocity = fly_velocity(view, delta);
      break;
    }
    case DragKind::Orbit:
      if (!io.MouseDown[ImGuiMouseButton_Left]) {
        EndDrag();
        break;
      }
      view.camera.Orbit(drag_.pivot, -delta.x * kOrbitRadiansPerPixel,
                        -delta.y * kOrbitRadiansPerPixel);
      break;
    case DragKind::Pan:
      if (!io.MouseDown[ImGuiMouseButton_Middle]) {
        EndDrag();
        break;
      }
      view.camera.Pan(delta, view.area.Height());
      break;
    case DragKind::Click:
      if (!io.MouseDown[ImGuiMouseButton_Left]) {
        const f32 slack = kClickSlackPixels * ImGui::GetStyle().FontScaleMain;
        if (hovered && io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] <= slack * slack) {
          Pick(index, mouse, ImGui::GetStyle().FontScaleMain);
        }
        EndDrag();
      }
      break;
    case DragKind::None:
    case DragKind::Divider:
      break;
    }
  }
  view.camera.Update(delta_seconds, velocity);
  if (ReducedMotion())
    view.camera.Arrive();
}

void Viewport::Pick(size_t index, ImVec2 mouse, f32 scale) {
  const View &view = *views_[index];
  const glm::vec2 point(mouse.x - view.area.min.x, mouse.y - view.area.min.y);
  const glm::vec2 size(view.area.Width(), view.area.Height());
  const gfx_3d::RenderCameraDesc camera = view.camera.Desc(size.x / size.y);
  ecs::World &world = document_.World();

  std::optional<EditId> hit;
  if (IconsShown()) {
    hit = PickMarker(CollectMarkers(world, directory_, scene_, camera, size), point,
                     kMarkerHitPixels * scale);
  }
  if (!hit) {
    picker_.Rebuild(world, scene_);
    if (const auto entity = picker_.Pick(point / size, camera)) {
      hit = directory_.IdOf(entity->entity);
    }
  }
  const bool toggle = ImGui::GetIO().KeyCtrl;
  if (hit) {
    toggle ? selection_.Toggle(*hit) : selection_.Set(*hit);
  } else if (!toggle) {
    selection_.Clear();
  }
}

std::optional<std::pair<glm::vec3, f32>> Viewport::SelectionBounds() const {
  ecs::World &world = document_.World();
  glm::vec3 lo(std::numeric_limits<f32>::max());
  glm::vec3 hi(std::numeric_limits<f32>::lowest());
  std::vector<ecs::Entity> open = selection_.Entities(directory_);
  while (!open.empty()) {
    const ecs::Entity entity = open.back();
    open.pop_back();
    if (const auto *matrices = world.TryGetConst<ecs::WorldTransformComponent>(entity)) {
      if (const gfx_3d::GpuMesh *mesh = MeshOf(world, entity, scene_)) {
        for (int corner = 0; corner < 8; ++corner) {
          const glm::vec3 local((corner & 1) != 0 ? mesh->aabb_max.x : mesh->aabb_min.x,
                                (corner & 2) != 0 ? mesh->aabb_max.y : mesh->aabb_min.y,
                                (corner & 4) != 0 ? mesh->aabb_max.z : mesh->aabb_min.z);
          const glm::vec3 point(matrices->world * glm::vec4(local, 1.0f));
          lo = glm::min(lo, point);
          hi = glm::max(hi, point);
        }
      } else {
        const glm::vec3 position(matrices->world[3]);
        lo = glm::min(lo, position - 0.5f);
        hi = glm::max(hi, position + 0.5f);
      }
    }
    const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
    for (ecs::Entity child = links != nullptr ? links->first_child : ecs::InvalidEntity;
         world.IsValid(child);) {
      open.push_back(child);
      const auto *next = world.TryGetConst<ecs::HierarchyComponent>(child);
      child = next != nullptr ? next->next_sibling : ecs::InvalidEntity;
    }
  }
  if (lo.x > hi.x) {
    return std::nullopt;
  }
  return std::pair{(lo + hi) * 0.5f, 0.5f * glm::distance(lo, hi)};
}

void Viewport::FocusSelection() {
  View &view = *views_[active_];
  if (const auto bounds = SelectionBounds()) {
    const f32 aspect = view.area.Height() > 0.0f ? view.area.Width() / view.area.Height() : 1.0f;
    view.camera.Frame(bounds->first, bounds->second, aspect);
  }
}

void Viewport::ViewCube(size_t index, f32 scale) {
  View &view = *views_[index];
  const f32 size = kCubeSize * scale;
  const ImVec2 corner(view.area.max.x - size - 8.0f * scale, view.area.min.y + 8.0f * scale);
  view.cube = {corner, {corner.x + size, corner.y + size}};

  const gfx_3d::RenderCameraDesc camera = view.camera.Desc(view.area.Width() / view.area.Height());
  const GizmoMatrices matrices = MakeGizmoMatrices(camera);
  glm::mat4 turned = matrices.view;
  glm::mat4 unused(1.0f);
  ImGuizmo::PushID(static_cast<int>(index));
  StyleViewCube();
  ImGuizmo::SetRect(view.area.min.x, view.area.min.y, view.area.Width(), view.area.Height());
  ImGuizmo::ViewManipulate(glm::value_ptr(turned), glm::value_ptr(matrices.projection),
                           ImGuizmo::TRANSLATE, ImGuizmo::WORLD, glm::value_ptr(unused),
                           view.camera.FocusDistance(), corner, {size, size}, 0);
  ImGuizmo::PopID();
  if (turned != matrices.view) {
    const glm::mat4 placed = glm::inverse(turned);
    view.camera.Place(glm::vec3(placed[3]), -glm::vec3(placed[2]), glm::vec3(placed[0]));
  }
}

bool Viewport::Manipulate(size_t index, const ThemeTokens &theme, f32 scale) {
  View &view = *views_[index];
  ecs::World &world = document_.World();
  const ecs::Entity primary = directory_.Resolve(selection_.Primary());
  if (!world.IsValid(primary) || !world.Has<ecs::TransformComponent>(primary)) {
    return false;
  }
  const auto *matrices = world.TryGetConst<ecs::WorldTransformComponent>(primary);
  if (matrices == nullptr) {
    return false;
  }
  // Something else, such as Undo, changed the history during the drag.
  if (gizmo_drag_ && gizmo_drag_->changed && undo_.Position() != gizmo_drag_->undo_position) {
    EndGizmoDrag(false);
  }

  glm::mat4 matrix(1.0f);
  if (gizmo_drag_) {
    matrix = gizmo_drag_->current;
  } else {
    glm::vec3 position;
    glm::quat rotation;
    glm::vec3 stretch;
    world::DecomposeTRS(matrices->world, position, rotation, stretch);
    matrix = glm::translate(glm::mat4(1.0f), position);
    if (gizmo_.local || gizmo_.mode == GizmoMode::Scale) {
      matrix *= glm::mat4_cast(rotation);
    }
  }
  const glm::mat4 before = matrix;
  const f32 width = view.area.Width();
  const f32 height = view.area.Height();
  const GizmoMatrices gizmo = MakeGizmoMatrices(view.camera.Desc(width / height));
  const f32 step = gizmo_.mode == GizmoMode::Translate ? kMoveSnap
                   : gizmo_.mode == GizmoMode::Rotate  ? kTurnSnap
                                                       : kScaleSnap;
  const std::array<f32, 3> snap{step, step, step};

  ImGuizmo::PushID(static_cast<int>(index));
  StyleGizmo(theme, scale);
  ImGuizmo::SetRect(view.area.min.x, view.area.min.y, width, height);
  ImGuizmo::SetOrthographic(false);
  ImGuizmo::AllowAxisFlip(false); // an arrow always points along its axis
  ImGuizmo::SetGizmoSizeClipSpace(2.0f * kGizmoAxisPixels * scale / std::max(width, height));
  ImDrawList *const draw_list = ImGui::GetWindowDrawList();
  draw_list->PushClipRect(view.area.min, view.area.max, true);
  // ImGuizmo tests the pointer against its handles wherever they project, even outside the
  // picture. A view whose picture the pointer is not on does not get to see it, and neither does
  // any while Ctrl is held: a Ctrl click selects, also where the gizmo covers the entity.
  ImGuiIO &io = ImGui::GetIO();
  const ImVec2 mouse = io.MousePos;
  if (!gizmo_drag_ && (io.KeyCtrl || !view.area.Contains(mouse) || view.pill.Contains(mouse) ||
                       view.cube.Contains(mouse))) {
    io.MousePos = {-1e6f, -1e6f};
  }
  const bool changed =
      ImGuizmo::Manipulate(glm::value_ptr(gizmo.view), glm::value_ptr(gizmo.projection),
                           Operation(gizmo_.mode), gizmo_.local ? ImGuizmo::LOCAL : ImGuizmo::WORLD,
                           glm::value_ptr(matrix), nullptr, gizmo_.snap ? snap.data() : nullptr);
  io.MousePos = mouse;
  draw_list->PopClipRect();
  const bool held = ImGuizmo::IsUsing();
  ImGuizmo::PopID();

  if (held && !gizmo_drag_) {
    undo_.Seal();
    gizmo_drag_ =
        GizmoDrag{index, before, matrix, GatherDragEntities(world, directory_, selection_.Ids())};
    active_ = index;
    ImGui::SetActiveID(ImGui::GetID("##viewport_gizmo"), ImGui::GetCurrentWindow());
  }
  if (!gizmo_drag_ || gizmo_drag_->view != index) {
    return false;
  }
  ImGui::KeepAliveID(ImGui::GetID("##viewport_gizmo"));
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    EndGizmoDrag(true);
    return true;
  }
  bool moved = false;
  if (changed) {
    gizmo_drag_->current = matrix;
    const VoidResult applied = undo_.Execute(
        MakeSetPoses(Context(), MoveSelection(gizmo_drag_->entities, gizmo_drag_->start, matrix)));
    if (applied) {
      gizmo_drag_->changed = true;
      gizmo_drag_->undo_position = undo_.Position();
      moved = true;
    } else {
      MOSAIC_LOG_WARN(LogViewport, "The drag was not applied: {}", applied.error().message);
    }
  }
  if (!held) {
    EndGizmoDrag(false);
  }
  return moved;
}

void Viewport::EndGizmoDrag(bool cancel) {
  if (!gizmo_drag_) {
    return;
  }
  // Lets go of the handle; ImGuizmo does so only for the id that holds it.
  ImGuizmo::PushID(static_cast<int>(gizmo_drag_->view));
  ImGuizmo::Enable(false);
  ImGuizmo::Enable(true);
  ImGuizmo::PopID();
  if (cancel && gizmo_drag_->changed && undo_.Position() == gizmo_drag_->undo_position) {
    // Merging the start poses into the step and taking it back leaves no trace of the drag, and
    // a redo of it changes nothing.
    VoidResult restored = undo_.Execute(MakeSetPoses(
        Context(), MoveSelection(gizmo_drag_->entities, gizmo_drag_->start, gizmo_drag_->start)));
    undo_.Seal();
    if (restored) {
      restored = undo_.Undo();
    }
    if (!restored) {
      MOSAIC_LOG_WARN(LogViewport, "The drag was not taken back: {}", restored.error().message);
    }
  }
  undo_.Seal();
  gizmo_drag_.reset();
  ImGui::ClearActiveID();
}

bool Viewport::UsingGameCamera(size_t index) const noexcept {
  return index == 0u && document_.Play() != PlayMode::Editing && use_game_camera_ &&
         game_camera_active_;
}

void Viewport::DrawOverlays(ImDrawList &draw_list, size_t index, const ThemeTokens &theme,
                            f32 scale) {
  if (UsingGameCamera(index)) {
    return;
  }
  const View &view = *views_[index];
  const glm::vec2 size(view.area.Width(), view.area.Height());
  const gfx_3d::RenderCameraDesc camera = view.camera.Desc(size.x / size.y);
  ecs::World &world = document_.World();
  draw_list.PushClipRect(view.area.min, view.area.max, true);
  DrawShapes(draw_list, world, selection_.Entities(directory_), camera, view.area.min, size,
             ToImU32(theme.colors.accent), 1.25f * scale);
  if (IconsShown()) {
    DrawMarkers(draw_list, CollectMarkers(world, directory_, scene_, camera, size), view.area.min,
                selection_, theme, scale);
  }
  draw_list.PopClipRect();
}

void Viewport::DrawPicture(UiFrame &frame, size_t index, const ThemeTokens &theme, f32 scale,
                           bool tabs) {
  View &view = *views_[index];
  const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
  const u32 width = static_cast<u32>(std::max(1.0f, std::round(view.area.Width() * density.x)));
  const u32 height = static_cast<u32>(std::max(1.0f, std::round(view.area.Height() * density.y)));
  const bool large_jump = view.active_w == 0u || view.active_h == 0u ||
                          width > view.active_w * 2u || width * 2u < view.active_w ||
                          height > view.active_h * 2u || height * 2u < view.active_h;
  if (large_jump) {
    view.active_w = width;
    view.active_h = height;
    view.pending_w = width;
    view.pending_h = height;
    view.resize_stable_seconds = 0.0f;
  } else if (width != view.active_w || height != view.active_h) {
    if (width == view.pending_w && height == view.pending_h) {
      view.resize_stable_seconds += frame.DeltaSeconds();
      if (view.resize_stable_seconds >= 0.12f) {
        view.active_w = width;
        view.active_h = height;
        view.resize_stable_seconds = 0.0f;
      }
    } else {
      view.pending_w = width;
      view.pending_h = height;
      view.resize_stable_seconds = 0.0f;
    }
  } else {
    view.pending_w = width;
    view.pending_h = height;
    view.resize_stable_seconds = 0.0f;
  }
  pictures_[index] = view.scene_view.Picture(frame.Graph(), view.active_w, view.active_h);

  const f32 rounding = theme.geometry.viewport_rounding_px * scale;
  const ImDrawFlags corners = tabs ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersAll;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  draw_list.AddImageRounded(frame.Texture(pictures_[index]), view.area.min, view.area.max,
                            {0.0f, 0.0f}, {1.0f, 1.0f}, IM_COL32_WHITE, rounding, corners);
  if (const PlayMode play = document_.Play(); play != PlayMode::Editing) {
    // Inside the picture, where nothing cuts it off.
    const f32 width = std::round(2.0f * scale);
    const f32 half = 0.5f * width;
    draw_list.AddRect(
        {view.area.min.x + half, view.area.min.y + half},
        {view.area.max.x - half, view.area.max.y - half},
        ToImU32(play == PlayMode::Paused ? theme.colors.warning : theme.colors.success),
        std::max(rounding - half, 0.0f), width, corners);
    return;
  }
  const bool keyed = split_ && index == active_;
  draw_list.AddRect(view.area.min, view.area.max,
                    ToImU32(keyed ? theme.colors.accent : theme.glass_overlays.border), rounding,
                    1.0f, corners);
}

void Viewport::Render(UiFrame &frame, size_t index, const ThemeTokens &theme, f32 scale) {
  View &view = *views_[index];
  const std::array<u32, 2> extent = frame.Graph().Extent(pictures_[index]);
  ecs::World &world = document_.World();

  std::vector<SelectedMesh> selected;
  for (const ecs::Entity entity : selection_.Entities(directory_)) {
    const auto *matrices = world.TryGetConst<ecs::WorldTransformComponent>(entity);
    if (matrices != nullptr && MeshOf(world, entity, scene_) != nullptr) {
      selected.push_back(
          {world.TryGetConst<ecs::RenderMeshRefComponent>(entity)->mesh, matrices->world});
    }
  }

  SceneViewInput input{};
  input.scene = &scene_;
  const f32 aspect = static_cast<f32>(extent[0]) / static_cast<f32>(extent[1]);
  input.camera = view.camera.Desc(aspect);
  const bool shows_game = index == 0u && document_.Play() != PlayMode::Editing && use_game_camera_;
  bool using_game_cam = false;
  if (shows_game) {
    gfx_3d::RenderCameraDesc game_cam{};
    if (gfx_3d::EcsRenderSync::ExtractActiveCamera(world, aspect, game_cam)) {
      input.camera = game_cam;
      using_game_cam = true;
    }
    game_camera_active_ = using_game_cam;
  } else if (index == 0u) {
    game_camera_active_ = false;
  }
  input.sun = sun_;
  input.lights = lights_;
  input.settings = Settings();
  if (sky_light_.env_cubemap.texture) {
    input.ibl = gfx_3d::IblInput::From(sky_light_);
  }
  input.shading = using_game_cam ? ShadingMode::Lit : view.shading;
  // Occlusion and wireframe are for judging shapes, which a sky would only distract from.
  std::optional<BackgroundStyle> background;
  if (!using_game_cam && (sky_->AsF64() == 0.0 || view.shading == ShadingMode::AmbientOcclusion ||
                          view.shading == ShadingMode::Wireframe)) {
    background = Background(theme, view.shading);
    input.sky = false;
    const f32 exposure = input.settings != nullptr && view.shading == ShadingMode::Lit
                             ? input.settings->environment.exposure
                             : 1.0f;
    input.background = BeforeToneMapping((background->top + background->bottom) * 0.5f) / exposure;
  }
  std::optional<GridStyle> grid;
  if (!using_game_cam && view.shading != ShadingMode::AmbientOcclusion) {
    glm::vec4 x_axis = theme.colors.axis_x;
    x_axis.a = 0.9f;
    glm::vec4 z_axis = theme.colors.axis_z;
    z_axis.a = 0.9f;
    const bool dark = background && (view.shading == ShadingMode::Wireframe ||
                                     theme.polarity == ThemePolarity::Dark);
    grid = GridStyle{dark ? kGridOnDark : kGridOnLight, x_axis, z_axis};
  }
  const OutlineStyle outline{theme.colors.accent, kOutlinePixels * scale};
  // Also without a camera, because StepGame lets it take the pointer.
  const bool game_ui = shows_game && PrepareGameUi();
  input.overlay = [&](gfx::FrameBuilder &graph, const gfx_3d::Forward3DTargets &targets) {
    if (!using_game_cam) {
      passes_->AddGround(graph, targets, input.camera, grid, background);
      passes_->AddOutline(graph, targets, scene_, input.camera, selected, outline);
    }
    if (game_ui) {
      (void)game_ui_.AddToGraph(graph, {.target = targets.output,
                                        .world = &world,
                                        .pass_name = "GameUi",
                                        .clear_target = false,
                                        .scene = {.viewport_px = {static_cast<f32>(extent[0]),
                                                                  static_cast<f32>(extent[1])}},
                                        .assets = &*game_assets_});
    }
  };
  if (VoidResult added = view.scene_view.AddToGraph(frame.Graph(), pictures_[index], input);
      !added) {
    frame.Graph().Fail(std::move(added.error()));
  }
}

void Viewport::DrawHelp(const ScreenRect &area, const ThemeTokens &theme, f32 scale) const {
  const CommandDesc *const palette = app_.Query<CommandRegistry>()->Find("palette.open");
  const std::string help = palette != nullptr && palette->shortcut
                               ? std::format("Empty scene. Press {} to create something.",
                                             FormatKeyChord(*palette->shortcut))
                               : "Empty scene. The Create menu adds something.";
  const ImVec2 size = ImGui::CalcTextSize(help.c_str());
  if (size.x + 40.0f * scale > area.max.x - area.min.x)
    return; // half a sentence helps nobody
  // Quiet, and low enough to stay out of the way of what is made first.
  const ImVec2 center(0.5f * (area.min.x + area.max.x), area.max.y - 78.0f * scale);
  const ImVec2 at(std::round(center.x - 0.5f * size.x), std::round(center.y - 0.5f * size.y));
  const ImVec2 pad(12.0f * scale, 5.0f * scale);
  glm::vec4 surface = theme.glass_overlays.surface;
  surface.a = std::max(surface.a, 0.8f);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  draw_list.AddRectFilled({at.x - pad.x, at.y - pad.y},
                          {at.x + size.x + pad.x, at.y + size.y + pad.y}, ToImU32(surface),
                          0.5f * size.y + pad.y);
  draw_list.AddText(at, ToImU32(theme.colors.text_muted), help.c_str());
}

void Viewport::DrawFreeCameraBanner(const ScreenRect &area, const ThemeTokens &theme,
                                    f32 scale) const {
  const std::string text = std::format("Free Camera  |  WASD Move  |  Space Up  |  Shift Down  |  "
                                       "Scroll Speed ({:.1f})  |  Esc Exit",
                                       fly_speed_);
  const ImVec2 size = ImGui::CalcTextSize(text.c_str());
  const f32 top = area.min.y + 10.0f * scale;
  const ImVec2 pad(12.0f * scale, 5.0f * scale);
  const ImVec2 min(std::round(0.5f * (area.min.x + area.max.x - size.x) - pad.x), std::round(top));
  const ImVec2 max(min.x + size.x + 2.0f * pad.x, min.y + size.y + 2.0f * pad.y);
  glm::vec4 surface = theme.glass_overlays.surface;
  surface.a = std::max(surface.a, 0.9f);
  const f32 rounding = 0.5f * (max.y - min.y);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  draw_list.AddRectFilled(min, max, ToImU32(surface), rounding);
  draw_list.AddRect(min, max, ToImU32(theme.colors.accent), rounding);
  draw_list.AddText({min.x + pad.x, min.y + pad.y}, ToImU32(theme.colors.text_primary),
                    text.c_str());
}

void Viewport::Draw(UiFrame &frame) {
  const ImVec2 window = ImGui::GetWindowPos();
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const ScreenRect panel{min,
                         {window.x + ImGui::GetWindowWidth(), window.y + ImGui::GetWindowHeight()}};
  if (panel.Width() < 32.0f || panel.Height() < 32.0f) {
    return;
  }
  // A row of tabs above the content leaves the upper corners to it.
  const bool tabs = min.y > window.y + 1.0f;
  const ThemeTokens &theme = theme_.Current();
  const f32 scale = ImGui::GetStyle().FontScaleMain;
  const f32 gap = std::round(theme.geometry.content_gap_px * scale);
  const size_t count = ViewCount();

  game_mouse_ = false;
  game_keyboard_ = false;
  if (document_.Play() == PlayMode::Playing) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool over_view0 = views_[0]->area.Contains(mouse) && !views_[0]->pill.Contains(mouse);
    const bool hovered =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && over_view0;
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (hovered || focused) {
      frame.AllowGameInput(hovered, focused);
    }
    game_mouse_ = hovered;
    game_keyboard_ = focused;
  }
  ImGuizmo::BeginFrame();
  Layout(panel, gap);
  MoveDivider(panel, gap);
  Layout(panel, gap);
  if (drag_.kind == DragKind::Free && UsingGameCamera(drag_.view)) {
    EndDrag();
  }
  if (pending_free_ && UsingGameCamera(active_)) {
    pending_free_ = false;
  }
  for (size_t i = 0; i < count; ++i) {
    if (!UsingGameCamera(i)) {
      Navigate(i, frame.DeltaSeconds());
    }
  }

  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  draw_list.PushClipRect(panel.min, panel.max, false);
  // Bottom to top: the pictures, what marks entities, and the handles. The handles come first
  // here, so that everything else shows where they moved the entities to.
  draw_list.ChannelsSplit(3);
  draw_list.ChannelsSetCurrent(2);
  ImGuizmo::SetDrawlist(&draw_list);
  if (gizmo_drag_ && (gizmo_drag_->view >= count ||
                      !document_.World().IsValid(directory_.Resolve(selection_.Primary())))) {
    EndGizmoDrag(false);
  }
  bool moved = false;
  for (size_t i = 0; i < count; ++i) {
    if (UsingGameCamera(i) || drag_.kind == DragKind::Free) {
      continue;
    }
    if (!gizmo_drag_) {
      ViewCube(i, scale);
    }
    moved = Manipulate(i, theme, scale) || moved;
  }
  if (moved) {
    SubmitScene();
  }
  draw_list.ChannelsSetCurrent(0);
  for (size_t i = 0; i < count; ++i) {
    DrawPicture(frame, i, theme, scale, tabs);
  }
  draw_list.ChannelsSetCurrent(1);
  for (size_t i = 0; i < count; ++i) {
    DrawOverlays(draw_list, i, theme, scale);
  }
  draw_list.ChannelsMerge();

  for (size_t i = 0; i < count; ++i) {
    View &view = *views_[i];
    const f32 opacity =
        drag_.kind == DragKind::Free && drag_.view == i
            ? 0.0f
            : std::clamp(1.0f - (view.still_seconds - kPillSeconds) / kPillFadeSeconds, 0.0f, 1.0f);
    bool toggle_free = false;
    ImGui::PushID(static_cast<int>(i));
    view.pill = DrawToolbar(
        {theme, *shared_ref_, *app_.Query<CommandRegistry>(), gizmo_, *sky_, *icons_,
         IsFreeCamera(), &toggle_free},
        {0.5f * (view.area.min.x + view.area.max.x), view.area.max.y - 10.0f * scale},
        view.area.max.x - view.area.min.x - 16.0f * scale, opacity, scale, view.shading);
    ImGui::PopID();
    if (toggle_free) {
      active_ = i;
      SetFreeCamera(!IsFreeCamera());
    }
    Render(frame, i, theme, scale);
  }
  if (document_.World().EntityCount() == 0u) {
    DrawHelp(views_[active_]->area, theme, scale);
  }
  for (size_t i = 0; i < count; ++i) {
    DropTarget(i);
  }
  if (drag_.kind == DragKind::Free) {
    DrawFreeCameraBanner(views_[drag_.view]->area, theme, scale);
  }
  draw_list.PopClipRect();
}

} // namespace mosaic::editor
