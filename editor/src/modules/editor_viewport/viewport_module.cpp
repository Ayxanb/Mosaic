#include "modules/editor_viewport/viewport_module.hpp"

#include <array>
#include <string>
#include <utility>
#include <vector>

#include <IconsLucide.h>

#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_viewport/models.hpp"
#include "modules/editor_viewport/viewport.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPanel = "viewport";
constexpr const char *kStage = "FrameUpdate";
constexpr const char *kSystem = "editor.viewport";
constexpr const char *kIcons = "viewport.icons";
constexpr const char *kSky = "viewport.sky";
constexpr std::array kCommands = {
    "gizmo.cycle",       "gizmo.translate",      "gizmo.rotate",   "gizmo.scale",
    "gizmo.space",       "snap.toggle",          "viewport.focus", "viewport.free_camera",
    "viewport.split",    "viewport.game_camera", "create.empty",   "create.point_light",
    "create.spot_light", "create.sun",           "create.camera",  "create.cube",
    "create.sphere",     "create.cylinder",      "create.plane",   "collider.mesh",
    "collider.convex",
};

[[nodiscard]] Viewport &View(App &app) { return *app.Query<Viewport>(); }

// The fly keys are also gizmo shortcuts.
[[nodiscard]] bool NotFlying(App &app) {
  return !View(app).IsFlying() && !input::IsButtonHeldRaw(input::Buttons::Right);
}

[[nodiscard]] VoidResult Create(App &app, const char *name, const glm::quat &rotation,
                                std::vector<NewComponent> components) {
  const EditContext ctx{*app.Query<SceneDocument>(), *app.Query<EntityDirectory>(),
                        *app.Query<SelectionService>(), *app.Query<serialize::TypeRegistry>()};
  return app.Query<UndoStack>()->Execute(
      MakeCreateEntity(ctx, {.name = name,
                             .pose = {.position = View(app).FocusPoint(), .rotation = rotation},
                             .components = std::move(components)}));
}

[[nodiscard]] VoidResult CreateLight(App &app, const char *name, const glm::quat &rotation,
                                     const ecs::LightComponent &light) {
  MOSAIC_TRY_ASSIGN(JsonValue data,
                    ComponentJson(*app.Query<serialize::TypeRegistry>(), "light", light));
  return Create(app, name, rotation, {{"light", std::move(data)}});
}

[[nodiscard]] VoidResult CreateShape(App &app, const char *name, const char *shape) {
  MOSAIC_TRY_ASSIGN(JsonValue data, ComponentJson(*app.Query<serialize::TypeRegistry>(), "mesh",
                                                  ecs::MeshAssetComponent{.mesh = shape}));
  return Create(app, name, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), {{"mesh", std::move(data)}});
}

// The mesh component of the primary selected entity, or null.
[[nodiscard]] const ecs::MeshAssetComponent *SelectedMesh(App &app) {
  const ecs::World &world = std::as_const(*app.Query<SceneDocument>()).World();
  const ecs::Entity entity =
      app.Query<EntityDirectory>()->Resolve(app.Query<SelectionService>()->Primary());
  return world.IsValid(entity) ? world.TryGetConst<ecs::MeshAssetComponent>(entity) : nullptr;
}

[[nodiscard]] VoidResult AddColliderCommand(CommandRegistry &commands, const char *id,
                                            const char *title, const char *icon, bool convex) {
  return commands.Add(
      {.id = id,
       .title = title,
       .category = "Physics",
       .icon = icon,
       .enabled =
           [](App &app) {
             return SelectedMesh(app) != nullptr &&
                    app.Query<serialize::TypeRegistry>()->Find("mesh_collider") != nullptr;
           },
       .needs = "Select an entity with a mesh first.",
       .run = [convex](App &app) -> VoidResult {
         const ecs::MeshAssetComponent *const mesh = SelectedMesh(app);
         if (mesh == nullptr) {
           return std::unexpected(
               Error{ErrorCategory::InvalidArgument, "Select an entity with a mesh first"});
         }
         MOSAIC_TRY_ASSIGN(ColliderGeometry geometry,
                           ReadCollider(app.Query<ProjectManager>()->Content(), *mesh));
         const EditContext ctx{*app.Query<SceneDocument>(), *app.Query<EntityDirectory>(),
                               *app.Query<SelectionService>(),
                               *app.Query<serialize::TypeRegistry>()};
         MOSAIC_TRY_ASSIGN(auto step, MakeMeshCollider(ctx, ctx.selection.Primary(),
                                                       std::move(geometry), convex));
         return app.Query<UndoStack>()->Execute(std::move(step));
       }});
}

[[nodiscard]] VoidResult AddCreateCommands(CommandRegistry &commands) {
  MOSAIC_TRY(commands.Add({.id = "create.empty",
                           .title = "Empty Entity",
                           .category = "Create",
                           .icon = ICON_LC_CIRCLE_DASHED,
                           .run = [](App &app) {
                             return Create(app, "Empty", glm::quat(1.0f, 0.0f, 0.0f, 0.0f), {});
                           }}));
  MOSAIC_TRY(commands.Add({.id = "create.point_light",
                           .title = "Point Light",
                           .category = "Create",
                           .icon = ICON_LC_LIGHTBULB,
                           .run = [](App &app) {
                             return CreateLight(app, "Point Light",
                                                glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                                {.type = rhi::LightType::POINT, .intensity = 8.0f});
                           }}));
  MOSAIC_TRY(commands.Add({.id = "create.spot_light",
                           .title = "Spot Light",
                           .category = "Create",
                           .icon = ICON_LC_SPOTLIGHT,
                           .run = [](App &app) {
                             // Downwards.
                             return CreateLight(
                                 app, "Spot Light",
                                 glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f)),
                                 {.type = rhi::LightType::SPOT, .intensity = 12.0f});
                           }}));
  MOSAIC_TRY(commands.Add({.id = "create.sun",
                           .title = "Sun",
                           .category = "Create",
                           .icon = ICON_LC_SUN,
                           .run = [](App &app) {
                             const glm::quat rotation =
                                 glm::angleAxis(glm::radians(38.0f), glm::vec3(0.0f, 1.0f, 0.0f)) *
                                 glm::angleAxis(glm::radians(-48.0f), glm::vec3(1.0f, 0.0f, 0.0f));
                             return CreateLight(
                                 app, "Sun", rotation,
                                 {.type = rhi::LightType::DIRECTIONAL, .intensity = 3.2f});
                           }}));
  MOSAIC_TRY(commands.Add({.id = "create.camera",
                           .title = "Camera",
                           .category = "Create",
                           .icon = ICON_LC_VIDEO,
                           .run = [](App &app) -> VoidResult {
                             MOSAIC_TRY_ASSIGN(JsonValue data,
                                               ComponentJson(*app.Query<serialize::TypeRegistry>(),
                                                             "camera", ecs::CameraComponent{}));
                             return Create(app, "Camera", glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                           {{"camera", std::move(data)}});
                           }}));
  MOSAIC_TRY(commands.Add({.id = "create.cube",
                           .title = "Cube",
                           .category = "Create",
                           .icon = ICON_LC_BOX,
                           .run = [](App &app) { return CreateShape(app, "Cube", "shape:box"); }}));
  MOSAIC_TRY(
      commands.Add({.id = "create.sphere",
                    .title = "Sphere",
                    .category = "Create",
                    .icon = ICON_LC_CIRCLE,
                    .run = [](App &app) { return CreateShape(app, "Sphere", "shape:sphere"); }}));
  MOSAIC_TRY(commands.Add(
      {.id = "create.cylinder",
       .title = "Cylinder",
       .category = "Create",
       .icon = ICON_LC_CYLINDER,
       .run = [](App &app) { return CreateShape(app, "Cylinder", "shape:cylinder"); }}));
  MOSAIC_TRY(
      commands.Add({.id = "create.plane",
                    .title = "Plane",
                    .category = "Create",
                    .icon = ICON_LC_SQUARE,
                    .run = [](App &app) { return CreateShape(app, "Plane", "shape:plane"); }}));
  return {};
}

[[nodiscard]] VoidResult AddCommands(CommandRegistry &commands) {
  using input::Keys;
  MOSAIC_TRY(commands.Add({.id = "gizmo.cycle",
                           .title = "Next Gizmo Mode",
                           .category = "Gizmo",
                           .icon = ICON_LC_MOVE_3D,
                           .run = [](App &app) -> VoidResult {
                             GizmoMode &mode = View(app).Gizmo().mode;
                             mode = static_cast<GizmoMode>((static_cast<int>(mode) + 1) % 3);
                             return {};
                           }}));
  struct Mode {
    const char *id;
    const char *title;
    const char *icon;
    Keys key;
    VoidResult (*run)(App &);
  };
  const std::array<Mode, 3> modes{{
      {"gizmo.translate", "Move", ICON_LC_MOVE, Keys::W,
       [](App &app) -> VoidResult {
         View(app).Gizmo().mode = GizmoMode::Translate;
         return {};
       }},
      {"gizmo.rotate", "Rotate", ICON_LC_ROTATE_3D, Keys::E,
       [](App &app) -> VoidResult {
         View(app).Gizmo().mode = GizmoMode::Rotate;
         return {};
       }},
      {"gizmo.scale", "Scale", ICON_LC_SCALE_3D, Keys::R,
       [](App &app) -> VoidResult {
         View(app).Gizmo().mode = GizmoMode::Scale;
         return {};
       }},
  }};
  for (const Mode &mode : modes) {
    MOSAIC_TRY(commands.Add({.id = mode.id,
                             .title = mode.title,
                             .category = "Gizmo",
                             .icon = mode.icon,
                             .shortcut = KeyChord{.key = mode.key},
                             .enabled = &NotFlying,
                             .needs = "Not while the camera flies.",
                             .run = mode.run}));
  }
  MOSAIC_TRY(commands.Add({.id = "gizmo.space",
                           .title = "Toggle Local Axes",
                           .category = "Gizmo",
                           .icon = ICON_LC_GLOBE,
                           .shortcut = KeyChord{.key = Keys::X},
                           .enabled = &NotFlying,
                           .needs = "Not while the camera flies.",
                           .checked = [](App &app) { return View(app).Gizmo().local; },
                           .run = [](App &app) -> VoidResult {
                             View(app).Gizmo().local = !View(app).Gizmo().local;
                             return {};
                           }}));
  MOSAIC_TRY(commands.Add({.id = "snap.toggle",
                           .title = "Toggle Snapping",
                           .category = "Gizmo",
                           .icon = ICON_LC_MAGNET,
                           .checked = [](App &app) { return View(app).Gizmo().snap; },
                           .run = [](App &app) -> VoidResult {
                             View(app).Gizmo().snap = !View(app).Gizmo().snap;
                             return {};
                           }}));
  MOSAIC_TRY(commands.Add(
      {.id = "viewport.focus",
       .title = "Frame Selection",
       .category = "View",
       .icon = ICON_LC_FOCUS,
       .shortcut = KeyChord{.key = Keys::F},
       .enabled =
           [](App &app) { return NotFlying(app) && !app.Query<SelectionService>()->IsEmpty(); },
       .needs = "Select an entity first.",
       .run = [](App &app) -> VoidResult {
         View(app).FocusSelection();
         return {};
       }}));
  MOSAIC_TRY(commands.Add({.id = "viewport.free_camera",
                           .title = "Free Camera Mode",
                           .category = "View",
                           .icon = ICON_LC_NAVIGATION,
                           .shortcut = KeyChord{.key = Keys::F, .shift = true},
                           .checked = [](App &app) { return View(app).IsFreeCamera(); },
                           .run = [](App &app) -> VoidResult {
                             View(app).SetFreeCamera(!View(app).IsFreeCamera());
                             return {};
                           }}));
  MOSAIC_TRY(commands.Add({.id = "viewport.split",
                           .title = "Split View",
                           .category = "View",
                           .icon = ICON_LC_COLUMNS_2,
                           .shortcut = KeyChord{.key = Keys::Backslash, .ctrl = true},
                           .checked = [](App &app) { return View(app).IsSplit(); },
                           .run = [](App &app) -> VoidResult {
                             View(app).SetSplit(!View(app).IsSplit());
                             return {};
                           }}));
  MOSAIC_TRY(commands.Add({.id = "viewport.game_camera",
                           .title = "Game Camera in Play Mode",
                           .category = "View",
                           .icon = ICON_LC_VIDEO,
                           .checked = [](App &app) { return View(app).UseGameCamera(); },
                           .run = [](App &app) -> VoidResult {
                             View(app).SetUseGameCamera(!View(app).UseGameCamera());
                             return {};
                           }}));
  MOSAIC_TRY(AddColliderCommand(commands, "collider.mesh", "Mesh Collider from Mesh",
                                ICON_LC_SHAPES, false));
  MOSAIC_TRY(AddColliderCommand(commands, "collider.convex", "Convex Collider from Mesh",
                                ICON_LC_PENTAGON, true));
  return AddCreateCommands(commands);
}

// Takes back whatever of the module is registered.
void Remove(App &app) {
  for (const char *id : kCommands) {
    app.Query<CommandRegistry>()->Remove(id);
  }
  app.Query<UiRegistry>()->RemovePanel(kPanel);
  // Fails only for a system that was never added.
  (void)app.MainSchedule().RemoveSystem(kStage, kSystem);
  // Before the viewport, whose GpuScene it uses.
  app.RemoveResource<gfx_3d::MeshAssets>();
  app.RemoveResource<Viewport>();
  app.Query<cvar::CVarRegistry>()->Unregister(kIcons);
  app.Query<cvar::CVarRegistry>()->Unregister(kSky);
  app.Query<serialize::TypeRegistry>()->UnregisterModule(CurrentModuleId());
}

[[nodiscard]] VoidResult Register(App &app) {
  serialize::TypeRegistry &types = *app.Query<serialize::TypeRegistry>();
  MOSAIC_TRY(types.Register<ecs::LightComponent>("light", "Light", "Rendering"));
  MOSAIC_TRY(types.Register<ecs::CameraComponent>("camera", "Camera", "Rendering"));
  MOSAIC_TRY(types.Register<ecs::MeshAssetComponent>("mesh", "Mesh", "Rendering"));
  cvar::CVarRegistry &variables = *app.Query<cvar::CVarRegistry>();
  MOSAIC_TRY(variables.Register<bool>(kIcons, "Icons for entities without a mesh", "Viewport", true,
                                      false, true));
  MOSAIC_TRY(variables.Register<bool>(kSky, "The sky behind the scene, which lights it either way",
                                      "Viewport", false, false, true));
  MOSAIC_TRY_ASSIGN(Viewport * viewport, app.EmplaceResource<Viewport>(app));
  MOSAIC_TRY(viewport->Initialize());
  MOSAIC_TRY(app.MainSchedule().AddSystem(kStage, kSystem, [viewport](App &running) -> VoidResult {
    viewport->Update(static_cast<f32>(running.LastDeltaSeconds()));
    return {};
  }));
  MOSAIC_TRY(app.Query<UiRegistry>()->AddPanel(
      {.id = kPanel,
       .title = "Viewport",
       .icon = ICON_LC_BOX,
       .area = PanelArea::Center,
       .full_bleed = true,
       .draw = [viewport](UiFrame &frame) { viewport->Draw(frame); }}));
  return AddCommands(*app.Query<CommandRegistry>());
}

VoidResult Activate(App &app) {
  if (!app.Query<UiRegistry>() || !app.Query<ThemeService>() || !app.Query<EditorContent>() ||
      !app.Query<GraphicsServices>() || !app.Query<cvar::CVarRegistry>()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "editor.viewport needs the services of the editor host"});
  }
  VoidResult registered = Register(app);
  if (!registered) {
    Remove(app);
  }
  return registered;
}

VoidResult Deactivate(App &app) {
  Remove(app);
  return {};
}

} // namespace

ModuleDesc EditorViewportModule() {
  return {.id = "editor.viewport",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
