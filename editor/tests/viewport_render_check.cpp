// A program to look at, not a CTest test: the editor's host with editor.core, editor.viewport and a
// module that builds a scene and drives it. Takes the options of mosaic_editor. The environment
// variable EDITOR_CHECK_SCENE picks the state:
//   lit (default)          a few shapes, lights and a camera
//   select, lights         a selected box with its gizmo; a selected spot light and camera
//   split, empty           two views of different widths; a scene with nothing in it
//   hidden, nolight        a selection partly behind a mesh; shapes in a scene without a light
//   menu, woken, tabs      the pill's list of shading modes; the pill back after it faded, at
//                          --screenshot-frame 250; a panel sharing the viewport's place
//   unlit, ao, wireframe   the shading modes
//   gray                   unlit walls of known gray; prints where to read them
//   interact               scripted picks, drags, keys and camera moves, with a verdict for each;
//                          run with --max-frames 2200
//   perf1, perf2           frame rate and GPU time per pass with one and with two views; run with
//                          --no-vsync --max-frames 600
//   models                 mesh and material files of a temporary project, dropped by script and
//                          reloaded, with a verdict for each step; run with --max-frames 800, and
//                          take the picture with --screenshot-frame 300
//   perf_many              the same with 10,000 more entities and 500 more boxes

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/platform/events.hpp>
#include <mosaic/platform/keycodes.hpp>

#include "host/editor_host.hpp"
#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_assets/assets_module.hpp"
#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_viewport/viewport.hpp"
#include "modules/editor_viewport/viewport_module.hpp"
#include "scripted_input.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;
using Clock = std::chrono::steady_clock;

constexpr u32 kSetupFrame = 3u;
constexpr u32 kScriptFrame = 30u;
constexpr u32 kPerfWarmup = 120u;
constexpr const char *kSceneFile = EDITOR_CHECK_SCENE_FILE;
// A unit cube whose lower and upper faces have different materials, so two submeshes.
constexpr const char *kTwoObj = "mtllib two.mtl\n"
                                "v -0.5 -0.5 -0.5\nv 0.5 -0.5 -0.5\nv 0.5 0.5 -0.5\n"
                                "v -0.5 0.5 -0.5\nv -0.5 -0.5 0.5\nv 0.5 -0.5 0.5\n"
                                "v 0.5 0.5 0.5\nv -0.5 0.5 0.5\n"
                                "usemtl lower\nf 1 2 6 5\nf 2 1 4 3\nf 5 6 7 8\n"
                                "usemtl upper\nf 4 8 7 3\nf 1 5 8 4\nf 6 2 3 7\n";
constexpr const char *kTwoMtl = "newmtl lower\nKd 0.9 0.7 0.1\nnewmtl upper\nKd 0.1 0.7 0.3\n";
constexpr const char *kCrateObj = "v -0.5 -0.5 -0.5\nv 0.5 -0.5 -0.5\nv 0.5 0.5 -0.5\n"
                                  "v -0.5 0.5 -0.5\nv -0.5 -0.5 0.5\nv 0.5 -0.5 0.5\n"
                                  "v 0.5 0.5 0.5\nv -0.5 0.5 0.5\n"
                                  "f 1 2 6 5\nf 2 1 4 3\nf 5 6 7 8\n"
                                  "f 4 8 7 3\nf 1 5 8 4\nf 6 2 3 7\n";

// Lives on the App, which is all the module's plain functions are given.
struct Check {
  std::string scene{};
  App *app = nullptr;
  Viewport *viewport = nullptr;
  u32 frame = 0u;
  std::vector<std::function<void()>> script{};
  size_t step = 0u;
  u32 passed = 0u;
  u32 failed = 0u;
  Clock::time_point start{};
  Clock::time_point last{};
  std::map<std::string, f64> timings{};
  u32 timed = 0u;
  f64 viewport_ms = 0.0; ///< Of the timed frames.

  EditId box{}, sphere{}, cylinder{}, floor{}, spot{}, point{}, camera{};
  /// The file that the window "Source" offers to drag; empty while it is not shown.
  std::string dragged{};
  LocalPose box_start{};
  LocalPose sphere_start{};
  size_t history = 0u;
  f32 distance = 0.0f;
  GizmoMode mode{};
  glm::vec3 eye{0.0f};

  [[nodiscard]] EditContext Context() const {
    return {*app->Query<SceneDocument>(), *app->Query<EntityDirectory>(),
            *app->Query<SelectionService>(), *app->Query<serialize::TypeRegistry>()};
  }
  [[nodiscard]] ecs::World &World() const { return app->Query<SceneDocument>()->World(); }
  [[nodiscard]] SelectionService &Selection() const { return *app->Query<SelectionService>(); }
  [[nodiscard]] UndoStack &Undo() const { return *app->Query<UndoStack>(); }
  [[nodiscard]] ecs::Entity Entity(EditId id) const {
    return app->Query<EntityDirectory>()->Resolve(id);
  }
  [[nodiscard]] LocalPose Pose(EditId id) const {
    const auto &transform = World().GetConst<ecs::TransformComponent>(Entity(id));
    return {transform.position, transform.rotation, transform.scale};
  }

  void Run(const char *command) const {
    if (auto ran = app->Query<CommandRegistry>()->Run(*app, command); !ran) {
      std::printf("%s: %s\n", command, ran.error().message.c_str());
    }
  }

  void Expect(bool holds, const char *what) {
    std::printf("%s  %s\n", holds ? "PASS" : "FAIL", what);
    ++(holds ? passed : failed);
  }

  /// Where a point of the world appears in a view, in UI units.
  [[nodiscard]] ImVec2 At(const glm::vec3 &position, size_t view = 0) const {
    const ScreenRect area = viewport->PictureArea(view);
    const glm::vec2 size(area.Width(), area.Height());
    const auto pixel = ProjectPoint(viewport->Camera(view).Desc(size.x / size.y), size, position);
    return pixel ? ImVec2(area.min.x + pixel->x, area.min.y + pixel->y) : ImVec2(-1.0f, -1.0f);
  }

  /// The middle of an item of the pill, `across` units from its left edge. The pill is 314 units
  /// wide, centered 10 units above the picture's bottom.
  [[nodiscard]] ImVec2 Pill(f32 across) const {
    const ScreenRect area = viewport->PictureArea(0);
    const f32 scale = ImGui::GetStyle().FontScaleMain;
    return {0.5f * (area.min.x + area.max.x) + (across - 157.0f) * scale,
            area.max.y - 28.0f * scale};
  }
  /// The middle of an entry of the open popup.
  [[nodiscard]] static ImVec2 Entry(int index) {
    const ImGuiContext &context = *ImGui::GetCurrentContext();
    if (context.OpenPopupStack.empty() || context.OpenPopupStack.back().Window == nullptr) {
      return {-1.0f, -1.0f};
    }
    const ImGuiWindow &popup = *context.OpenPopupStack.back().Window;
    const f32 row = ImGui::GetTextLineHeightWithSpacing();
    return {popup.Pos.x + 0.5f * popup.Size.x,
            popup.Pos.y + popup.WindowPadding.y + (static_cast<f32>(index) + 0.4f) * row};
  }

  ImVec2 pointer{}; ///< Where the script moved it last.

  // The script: one entry a frame.
  void Then(std::function<void()> action) { script.push_back(std::move(action)); }
  void Wait(int frames) {
    for (int i = 0; i < frames; ++i) {
      Then([] {});
    }
  }
  /// The same number of frames, but slower ones for as long as `done` is false: reading files takes
  /// time and not frames, and more of it on a busy computer.
  void WaitFor(int frames, const std::function<bool()> &done) {
    for (int i = 0; i < frames; ++i) {
      Then([done] {
        if (!done()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
      });
    }
  }
  void Move(std::function<ImVec2()> to) {
    Then([this, to = std::move(to)] {
      const ImVec2 position = to();
      if (input::IsCursorLocked()) {
        test::LockedMotion() = {position.x - pointer.x, position.y - pointer.y};
      } else {
        ImGui::GetIO().AddMousePosEvent(position.x, position.y);
      }
      pointer = position;
    });
    Wait(1);
  }
  void Button(ImGuiMouseButton button, bool down) {
    Then([button, down] { ImGui::GetIO().AddMouseButtonEvent(button, down); });
    Wait(1);
  }
  void Key(ImGuiKey key, bool down) {
    Then([key, down] { ImGui::GetIO().AddKeyEvent(key, down); });
    Wait(1);
  }
  /// Presses and lets go of a key, as the window reports it.
  void Shortcut(input::Keys key) {
    Then([key] {
      events::Dispatch(events::KeyPressed{key});
      events::Dispatch(events::KeyReleased{key});
    });
    Wait(2);
  }
  void Click(std::function<ImVec2()> at) {
    Move(std::move(at));
    Button(ImGuiMouseButton_Left, true);
    Button(ImGuiMouseButton_Left, false);
  }
  /// Drags the pointer by `delta` from `from`, leaving the button down.
  void Grab(std::function<ImVec2()> from, ImVec2 delta) {
    Move(from);
    Button(ImGuiMouseButton_Left, true);
    Move([this, delta] { return ImVec2(pointer.x + delta.x, pointer.y + delta.y); });
    Wait(1);
  }
  /// The arrow of the gizmo at `position` along `axis`, 60 units from its center.
  [[nodiscard]] ImVec2 Handle(const glm::vec3 &position, const glm::vec3 &axis = {1.0f, 0.0f, 0.0f},
                              size_t view = 0) const {
    const ImVec2 center = At(position, view);
    const ImVec2 ahead = At(position + axis * 0.1f, view);
    const glm::vec2 along = glm::normalize(glm::vec2(ahead.x - center.x, ahead.y - center.y));
    const f32 reach = 60.0f * ImGui::GetStyle().FontScaleMain;
    return {center.x + along.x * reach, center.y + along.y * reach};
  }

  /// A point of the gizmo's ring around the world's Y axis, `degrees` from the side that faces the
  /// camera.
  [[nodiscard]] ImVec2 Ring(const glm::vec3 &position, f32 degrees) const {
    const EditorCamera &eye = viewport->Camera(0);
    const f32 depth = glm::dot(position - eye.Position(), eye.Forward());
    // ImGuizmo's arrows are 90 units long on screen, and its rings are 1.2 times as wide.
    const f32 radius = 1.2f * 90.0f * ImGui::GetStyle().FontScaleMain * 2.0f * depth *
                       std::tan(0.5f * EditorCamera::kFovY) / viewport->PictureArea(0).Height();
    glm::vec3 toward = eye.Position() - position;
    toward.y = 0.0f;
    return At(position + glm::angleAxis(glm::radians(degrees), glm::vec3(0.0f, 1.0f, 0.0f)) *
                             glm::normalize(toward) * radius);
  }
};

[[nodiscard]] EditId Make(Check &check, const char *name, const LocalPose &pose) {
  const auto made =
      check.Undo().Execute(MakeCreateEntity(check.Context(), {.name = name, .pose = pose}));
  if (!made) {
    std::printf("%s: %s\n", name, made.error().message.c_str());
  }
  check.Undo().Seal();
  return check.Selection().Primary();
}

[[nodiscard]] EditId Shape(Check &check, const char *name, const assets::LoadedMesh &mesh,
                           const gfx_3d::GpuMaterial &material, const LocalPose &pose) {
  const EditId id = Make(check, name, pose);
  gfx_3d::GpuScene &scene = check.viewport->Scene();
  const auto uploaded = scene.UploadMesh(check.app->Query<GraphicsServices>()->device, mesh);
  const auto created = scene.CreateMaterial(material);
  if (!uploaded || !created) {
    std::printf("%s has no mesh\n", name);
    return id;
  }
  check.World().Add<ecs::RenderMeshRefComponent>(
      check.Entity(id), ecs::RenderMeshRefComponent{.mesh = *uploaded, .material = *created});
  return id;
}

[[nodiscard]] EditId Light(Check &check, const char *name, const ecs::LightComponent &light,
                           const LocalPose &pose) {
  const EditId id = Make(check, name, pose);
  check.World().Add<ecs::LightComponent>(check.Entity(id), light);
  return id;
}

[[nodiscard]] glm::quat Turned(f32 yaw, f32 pitch) {
  return glm::angleAxis(glm::radians(yaw), glm::vec3(0.0f, 1.0f, 0.0f)) *
         glm::angleAxis(glm::radians(pitch), glm::vec3(1.0f, 0.0f, 0.0f));
}

void BuildScene(Check &check) {
  check.floor = Shape(check, "floor", assets::MakePlaneMesh(12.0f, 12.0f),
                      {.base_color = {0.45f, 0.45f, 0.47f, 1.0f}, .roughness = 0.9f}, {});
  check.box = Shape(check, "box", assets::MakeBoxMesh(),
                    {.base_color = {0.8f, 0.3f, 0.12f, 1.0f}, .roughness = 0.55f},
                    {.position = {-1.8f, 0.5f, 0.0f}, .rotation = Turned(20.0f, 0.0f)});
  check.sphere =
      Shape(check, "sphere", assets::MakeSphereMesh(0.65f, 48, 32),
            {.base_color = {0.9f, 0.9f, 0.92f, 1.0f}, .metallic = 1.0f, .roughness = 0.22f},
            {.position = {0.1f, 0.65f, -0.5f}});
  check.cylinder = Shape(check, "cylinder", assets::MakeCylinderMesh(0.45f, 1.5f, 48),
                         {.base_color = {0.12f, 0.45f, 0.35f, 1.0f}, .roughness = 0.4f},
                         {.position = {1.9f, 0.75f, 0.3f}});
  check.point = Light(check, "point",
                      {.type = rhi::LightType::POINT,
                       .color = {1.0f, 0.55f, 0.25f},
                       .intensity = 8.0f,
                       .range = 4.0f},
                      {.position = {-0.6f, 1.7f, 1.3f}});
  check.spot = Light(check, "spot",
                     {.type = rhi::LightType::SPOT,
                      .color = {0.35f, 0.55f, 1.0f},
                      .intensity = 30.0f,
                      .range = 4.5f},
                     {.position = {1.2f, 3.0f, 1.2f}, .rotation = Turned(0.0f, -90.0f)});
  (void)Light(check, "sun", {.type = rhi::LightType::DIRECTIONAL, .intensity = 2.5f},
              {.position = {-3.2f, 2.6f, -2.0f}, .rotation = Turned(38.0f, -48.0f)});
  check.camera =
      Make(check, "camera", {.position = {3.4f, 1.4f, 2.2f}, .rotation = Turned(58.0f, -12.0f)});
  check.World().Add<ecs::CameraComponent>(check.Entity(check.camera));
  (void)Make(check, "empty", {.position = {-3.0f, 0.9f, 1.8f}});
  check.Selection().Clear();
  check.viewport->Camera(0) =
      EditorCamera({0.0f, 0.7f, 0.0f}, glm::radians(22.0f), glm::radians(-22.0f), 8.0f);
}

void BuildGray(Check &check) {
  const auto wall = [&](const char *name, f32 gray, f32 x) {
    (void)Shape(check, name, assets::MakeBoxMesh(2.6f, 2.6f, 0.2f),
                {.base_color = {gray, gray, gray, 1.0f}}, {.position = {x, 0.0f, 0.0f}});
  };
  wall("half", 0.5f, -1.5f);
  wall("middle", 0.18f, 1.5f);
  check.Selection().Clear();
  check.viewport->Camera(0) = EditorCamera(glm::vec3(0.0f), 0.0f, 0.0f, 8.0f);
  check.viewport->Shading(0) = ShadingMode::Unlit;
}

void DragDivider(Check &check) {
  const auto middle = [&check] {
    const ScreenRect left = check.viewport->PictureArea(0);
    const ScreenRect right = check.viewport->PictureArea(1);
    return ImVec2(0.5f * (left.max.x + right.min.x), 0.5f * (left.min.y + left.max.y));
  };
  check.Grab(middle, {150.0f, 0.0f});
  check.Button(ImGuiMouseButton_Left, false);
}

void Interactions(Check &check) {
  const auto at = [&check](EditId id) {
    return [&check, id] { return check.At(check.Pose(id).position); };
  };
  const auto only = [&check](EditId id) {
    return check.Selection().Ids().size() == 1u && check.Selection().Primary() == id;
  };

  check.Click(at(check.box));
  check.Then([&check, only] { check.Expect(only(check.box), "a click picks the box"); });
  check.Key(ImGuiMod_Ctrl, true);
  check.Click(at(check.cylinder));
  check.Then([&check] {
    check.Expect(check.Selection().Ids().size() == 2u &&
                     check.Selection().Primary() == check.cylinder,
                 "Ctrl and a click adds the cylinder");
  });
  check.Click(at(check.cylinder));
  check.Then([&check, only] { check.Expect(only(check.box), "and takes it away again"); });
  check.Key(ImGuiMod_Ctrl, false);
  check.Click([&check] {
    const ScreenRect area = check.viewport->PictureArea(0);
    return ImVec2(area.min.x + 30.0f, area.min.y + 30.0f);
  });
  check.Then([&check] {
    check.Expect(check.Selection().IsEmpty(), "a click on nothing clears the selection");
  });
  check.Click(at(check.point));
  check.Then([&check, only] { check.Expect(only(check.point), "a click on an icon picks it"); });

  // A drag of one entity, taken back with Undo.
  check.Then([&check] {
    check.Selection().Set(check.box);
    check.Undo().Seal();
    check.box_start = check.Pose(check.box);
    check.history = check.Undo().Position();
  });
  check.Wait(3);
  check.Grab([&check] { return check.Handle(check.Pose(check.box).position); }, {90.0f, 20.0f});
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] {
    const LocalPose moved = check.Pose(check.box);
    std::printf("      moved by %.3f %.3f %.3f\n", moved.position.x - check.box_start.position.x,
                moved.position.y - check.box_start.position.y,
                moved.position.z - check.box_start.position.z);
    check.Expect(moved.position.x > check.box_start.position.x + 0.2f &&
                     moved.position.y == check.box_start.position.y &&
                     moved.position.z == check.box_start.position.z &&
                     moved.rotation == check.box_start.rotation &&
                     moved.scale == check.box_start.scale,
                 "the X arrow moves the box along X only");
    check.Expect(check.Undo().Position() == check.history + 1u, "as one undo step");
    check.Run("edit.undo");
    check.Expect(check.Pose(check.box) == check.box_start, "and Undo gives exactly the start pose");
  });

  // Escape during a drag.
  check.Wait(3);
  check.Grab([&check] { return check.Handle(check.Pose(check.box).position); }, {80.0f, 0.0f});
  check.Then([&check] {
    check.Expect(check.Pose(check.box).position.x != check.box_start.position.x,
                 "a held drag shows the entity moved");
  });
  check.Key(ImGuiKey_Escape, true);
  check.Key(ImGuiKey_Escape, false);
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] {
    check.Expect(check.Pose(check.box) == check.box_start, "Escape restores the start pose");
    check.Expect(check.Undo().Position() == check.history, "and leaves no step");
  });

  // Snapping.
  check.Then([&check] { check.Run("snap.toggle"); });
  check.Wait(3);
  check.Grab([&check] { return check.Handle(check.Pose(check.box).position); }, {90.0f, 0.0f});
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] {
    const f32 steps = (check.Pose(check.box).position.x - check.box_start.position.x) / 0.5f;
    check.Expect(std::abs(steps) > 0.5f && std::abs(steps - std::round(steps)) < 1e-4f,
                 "a snapping drag moves in steps of half a unit");
    check.Run("edit.undo");
    check.Run("snap.toggle");
  });

  // The pill.
  check.Then([&check] {
    check.Selection().Set(check.box);
    check.viewport->Gizmo().mode = GizmoMode::Translate;
  });
  check.Move([&check] { return check.Pill(46.0f); });
  check.Click([&check] { return check.Pill(46.0f); });
  check.Then([&check, only] {
    check.Expect(check.viewport->Gizmo().mode == GizmoMode::Rotate && only(check.box),
                 "the pill picks the gizmo and leaves the selection alone");
  });
  check.Click([&check] { return check.Pill(236.0f); });
  check.Wait(3);
  check.Click([] { return Check::Entry(1); });
  check.Then([&check, only] {
    check.Expect(check.viewport->Shading(0) == ShadingMode::Unlit && only(check.box),
                 "its list sets the shading of the view");
    check.viewport->Shading(0) = ShadingMode::Lit;
    check.viewport->Gizmo().mode = GizmoMode::Translate;
  });

  // Turning, in the world's axes.
  check.Then([&check] { check.viewport->Gizmo().mode = GizmoMode::Rotate; });
  check.Wait(3);
  check.Move([&check] { return check.Ring(check.Pose(check.box).position, 40.0f); });
  check.Button(ImGuiMouseButton_Left, true);
  check.Move([&check] { return check.Ring(check.Pose(check.box).position, 5.0f); });
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] {
    const LocalPose turned = check.Pose(check.box);
    const glm::quat delta = turned.rotation * glm::inverse(check.box_start.rotation);
    const f32 degrees = glm::degrees(2.0f * std::atan2(delta.y, delta.w));
    std::printf("      turned by %.2f degrees about Y\n", degrees);
    check.Expect(degrees < -20.0f && degrees > -50.0f && std::abs(delta.x) < 1e-5f &&
                     std::abs(delta.z) < 1e-5f && turned.position == check.box_start.position &&
                     turned.scale == check.box_start.scale,
                 "the Y ring turns the box about Y only");
    check.Run("edit.undo");
    check.Expect(check.Pose(check.box) == check.box_start, "and Undo turns it back exactly");
    check.viewport->Gizmo().mode = GizmoMode::Scale;
  });

  // Scaling, along the box's own X axis.
  const auto own_x = [&check] {
    const LocalPose pose = check.Pose(check.box);
    return check.Handle(pose.position, pose.rotation * glm::vec3(1.0f, 0.0f, 0.0f));
  };
  check.Wait(3);
  check.Grab(own_x, {60.0f, 8.0f});
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] {
    const LocalPose scaled = check.Pose(check.box);
    std::printf("      scaled to %.3f %.3f %.3f\n", scaled.scale.x, scaled.scale.y, scaled.scale.z);
    check.Expect(scaled.scale.x > 1.2f && scaled.scale.y == 1.0f && scaled.scale.z == 1.0f &&
                     scaled.position == check.box_start.position &&
                     scaled.rotation == check.box_start.rotation,
                 "the X handle scales the box along X only");
    check.Run("edit.undo");
    check.Expect(check.Pose(check.box) == check.box_start, "and Undo restores the scale exactly");
    check.viewport->Gizmo().mode = GizmoMode::Translate;
  });

  // Icons behind something fade, and viewport.icons turns them off.
  check.Then([&check] {
    check.Undo().Seal();
    const glm::vec3 eye = check.viewport->Camera(0).Position();
    const glm::vec3 box = check.Pose(check.box).position;
    const EditId behind = Make(check, "behind", {.position = box + (box - eye) * 0.25f});
    check.Selection().Clear();
    const ScreenRect area = check.viewport->PictureArea(0);
    const glm::vec2 size(area.Width(), area.Height());
    f32 hidden = -1.0f;
    f32 open = -1.0f;
    for (const Marker &marker : CollectMarkers(
             check.World(), *check.app->Query<EntityDirectory>(), check.viewport->Scene(),
             check.viewport->Camera(0).Desc(size.x / size.y), size)) {
      if (marker.id == behind) {
        hidden = marker.opacity;
      } else if (marker.id == check.point) {
        open = marker.opacity;
      }
    }
    check.Expect(open == 1.0f && hidden > 0.0f && hidden < 0.5f,
                 "an icon behind a mesh fades, one in front does not");
    check.Run("edit.undo");
    (void)check.app->Query<cvar::CVarRegistry>()->Find("viewport.icons")->FromString("false");
  });
  check.Wait(2);
  check.Click(at(check.point));
  check.Then([&check] {
    check.Expect(check.Selection().Primary() != check.point,
                 "with viewport.icons off a light's place picks what is behind it");
    check.Selection().Clear();
    (void)check.app->Query<cvar::CVarRegistry>()->Find("viewport.icons")->FromString("true");
  });

  // Two entities move together about the primary one.
  check.Then([&check] {
    const std::array<EditId, 2> both{check.sphere, check.box};
    check.Selection().Set(both);
    check.sphere_start = check.Pose(check.sphere);
  });
  check.Wait(3);
  check.Grab([&check] { return check.Handle(check.Pose(check.box).position); }, {70.0f, 0.0f});
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] {
    const f32 box = check.Pose(check.box).position.x - check.box_start.position.x;
    const f32 sphere = check.Pose(check.sphere).position.x - check.sphere_start.position.x;
    check.Expect(box > 0.2f && std::abs(box - sphere) < 1e-4f, "both selected entities move");
    check.Run("edit.undo");
    check.Expect(check.Pose(check.box) == check.box_start &&
                     check.Pose(check.sphere) == check.sphere_start,
                 "and one Undo restores both");
  });

  // The camera.
  const auto empty_spot = [&check] {
    const ScreenRect area = check.viewport->PictureArea(0);
    return ImVec2(area.min.x + 0.25f * area.Width(), area.min.y + 0.3f * area.Height());
  };
  check.Then([&check] {
    check.Selection().Clear();
    check.viewport->Gizmo().mode = GizmoMode::Rotate;
    check.eye = check.viewport->Camera(0).Position();
  });
  check.Move(empty_spot);
  check.Button(ImGuiMouseButton_Right, true);
  check.Key(ImGuiKey_W, true);
  check.Then([] { events::Dispatch(events::KeyPressed{input::Keys::W}); });
  check.Wait(12);
  check.Then([&check] {
    check.Expect(check.viewport->IsFlying(), "the right button flies");
    check.Expect(check.viewport->Gizmo().mode == GizmoMode::Rotate,
                 "W does not switch the gizmo while flying");
  });
  check.Key(ImGuiKey_W, false);
  check.Then([] { events::Dispatch(events::KeyReleased{input::Keys::W}); });
  check.Button(ImGuiMouseButton_Right, false);
  check.Wait(30);
  check.Then([&check] {
    const EditorCamera &camera = check.viewport->Camera(0);
    check.Expect(glm::distance(camera.Position(), check.eye) > 0.3f &&
                     glm::dot(camera.Position() - check.eye, camera.Forward()) > 0.0f,
                 "W flew forward");
    check.Expect(!check.viewport->IsFlying(), "letting go ends the flight");
    events::Dispatch(events::KeyPressed{input::Keys::W});
    events::Dispatch(events::KeyReleased{input::Keys::W});
  });
  check.Wait(2);
  check.Then([&check] {
    check.Expect(check.viewport->Gizmo().mode == GizmoMode::Translate,
                 "W picks the move gizmo otherwise");
    check.distance = check.viewport->Camera(0).FocusDistance();
  });
  check.Move(empty_spot);
  check.Then([] { ImGui::GetIO().AddMouseWheelEvent(0.0f, 2.0f); });
  check.Wait(3);
  check.Then([&check] {
    check.Expect(check.viewport->Camera(0).FocusDistance() < check.distance,
                 "the wheel dollies closer");
    check.eye = check.viewport->Camera(0).Forward();
  });
  check.Key(ImGuiMod_Alt, true);
  check.Grab(empty_spot, {60.0f, 0.0f});
  check.Button(ImGuiMouseButton_Left, false);
  check.Key(ImGuiMod_Alt, false);
  check.Then([&check] {
    check.Expect(glm::dot(check.viewport->Camera(0).Forward(), check.eye) < 0.99f,
                 "Alt and the left button orbit");
    check.Selection().Set(check.cylinder);
    check.Run("viewport.focus");
  });
  check.Wait(60);
  check.Then([&check] {
    check.Expect(glm::distance(check.viewport->Camera(0).FocusPoint(),
                               check.Pose(check.cylinder).position) < 0.05f,
                 "F frames the selection");
  });

  check.Then([&check] { check.eye = check.viewport->Camera(0).Forward(); });
  check.Move(empty_spot);
  check.Button(ImGuiMouseButton_Right, true);
  check.Move([empty_spot] {
    const ImVec2 from = empty_spot();
    return ImVec2(from.x + 90.0f, from.y);
  });
  check.Button(ImGuiMouseButton_Right, false);
  check.Then([&check] {
    const EditorCamera &camera = check.viewport->Camera(0);
    // To the right of where it looked before.
    check.Expect(glm::dot(camera.Forward(), check.eye) < 0.999f &&
                     glm::dot(camera.Right(), check.eye) < 0.0f,
                 "a drag with the right button looks around");
    check.Run("viewport.focus");
  });
  check.Wait(60);

  // The other shortcuts.
  check.Shortcut(input::Keys::E);
  check.Then([&check] {
    check.Expect(check.viewport->Gizmo().mode == GizmoMode::Rotate, "E picks the turning gizmo");
  });
  check.Shortcut(input::Keys::R);
  check.Then([&check] {
    check.Expect(check.viewport->Gizmo().mode == GizmoMode::Scale, "R the scaling one");
    check.Run("gizmo.cycle");
    check.Expect(check.viewport->Gizmo().mode == GizmoMode::Translate,
                 "and the next one after it is the moving one");
  });
  check.Shortcut(input::Keys::X);
  check.Then([&check] {
    check.Expect(check.viewport->Gizmo().local, "X switches to the entity's axes");
    check.Selection().Set(check.box);
    check.Run("viewport.focus");
  });
  check.Wait(60);

  // A drag along the box's own X axis.
  check.Then([&check] { check.box_start = check.Pose(check.box); });
  check.Grab(own_x, {50.0f, 0.0f});
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] {
    const LocalPose moved = check.Pose(check.box);
    const glm::vec3 path = moved.position - check.box_start.position;
    const glm::vec3 axis = check.box_start.rotation * glm::vec3(1.0f, 0.0f, 0.0f);
    std::printf("      moved by %.3f %.3f %.3f\n", path.x, path.y, path.z);
    check.Expect(glm::length(path) > 0.1f &&
                     std::abs(glm::dot(glm::normalize(path), axis)) > 0.9999f,
                 "which the X arrow then follows");
    check.Run("edit.undo");
    check.eye = check.viewport->Camera(0).Position();
  });
  check.Shortcut(input::Keys::X);

  // Panning and the cube.
  check.Move(empty_spot);
  check.Button(ImGuiMouseButton_Middle, true);
  check.Move([empty_spot] {
    const ImVec2 from = empty_spot();
    return ImVec2(from.x + 80.0f, from.y + 30.0f);
  });
  check.Button(ImGuiMouseButton_Middle, false);
  check.Wait(40);
  check.Then([&check] {
    const EditorCamera &camera = check.viewport->Camera(0);
    const glm::vec3 path = camera.Position() - check.eye;
    check.Expect(glm::length(path) > 0.1f && std::abs(glm::dot(path, camera.Forward())) < 1e-3f &&
                     glm::dot(path, camera.Right()) < 0.0f,
                 "the middle button moves the camera sideways, against the pointer");
    check.eye = camera.Forward();
    check.Selection().Clear();
  });
  check.Click([&check] {
    // The middle of the cube's corner of the picture, on the face towards the camera.
    const ScreenRect area = check.viewport->PictureArea(0);
    const f32 scale = ImGui::GetStyle().FontScaleMain;
    return ImVec2(area.max.x - 48.0f * scale, area.min.y + 52.0f * scale);
  });
  check.Wait(60);
  check.Then([&check] {
    const glm::vec3 forward = check.viewport->Camera(0).Forward();
    std::printf("      looks along %.3f %.3f %.3f\n", forward.x, forward.y, forward.z);
    const f32 along = std::max({std::abs(forward.x), std::abs(forward.y), std::abs(forward.z)});
    check.Expect(along > 0.99f, "a click on a face of the cube looks at it straight on");
    check.viewport->Camera(0) =
        EditorCamera({0.0f, 0.5f, 0.0f}, glm::radians(35.0f), glm::radians(-25.0f), 10.0f);
  });

  // Split: the view clicked last gets the keys.
  check.Then([&check] {
    check.Selection().Clear();
    const CommandDesc *split = check.app->Query<CommandRegistry>()->FindByShortcut(
        {.key = input::Keys::Backslash, .ctrl = true});
    check.Expect(split != nullptr && split->id == "viewport.split", "Ctrl+\\ is for splitting");
    check.Run("viewport.split");
  });
  check.Wait(3);
  check.Click([&check] {
    const ScreenRect area = check.viewport->PictureArea(1);
    return ImVec2(area.min.x + 30.0f, area.min.y + 30.0f);
  });
  check.Then([&check] {
    check.eye = check.viewport->Camera(0).Goal();
    check.Selection().Set(check.box);
  });
  check.Shortcut(input::Keys::F);
  check.Then([&check] {
    check.Expect(glm::distance(check.viewport->Camera(1).FocusPoint(),
                               check.Pose(check.box).position) < 0.05f &&
                     check.viewport->Camera(0).Goal() == check.eye,
                 "after a click on the second view, F moves its camera");
    check.Expect(check.viewport->HoldsPipeline(1), "a shown view has a renderer");
  });
  check.Wait(60);
  check.Then([&check] { check.box_start = check.Pose(check.box); });
  check.Grab(
      [&check] {
        const glm::vec3 position = check.Pose(check.box).position;
        return check.Handle(position, {1.0f, 0.0f, 0.0f}, 1);
      },
      {40.0f, 0.0f});
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] {
    const LocalPose moved = check.Pose(check.box);
    check.Expect(moved.position.x > check.box_start.position.x + 0.1f &&
                     moved.position.z == check.box_start.position.z,
                 "the gizmo of the second view drags too");
    check.Run("edit.undo");
    check.Run("viewport.split");
  });
  check.Wait(200);
  check.Then([&check] {
    check.Expect(check.viewport->HoldsPipeline(0) && !check.viewport->HoldsPipeline(1),
                 "a view that is not shown gives its renderer up");
  });
  // And gets it back.
  check.Then([&check] { check.Run("viewport.split"); });
  check.Wait(3);
  check.Then([&check] {
    check.Expect(check.viewport->HoldsPipeline(1), "a view shown again has one again");
    check.Run("viewport.split");
  });

  // Create commands.
  check.Wait(3);
  check.Then([&check] {
    for (const char *command : {"create.empty", "create.point_light", "create.spot_light",
                                "create.sun", "create.camera"}) {
      const size_t before = check.Undo().Position();
      const glm::vec3 focus = check.viewport->FocusPoint();
      check.Run(command);
      const bool placed =
          !check.Selection().IsEmpty() && check.Pose(check.Selection().Primary()).position == focus;
      check.Expect(placed && check.Undo().Position() == before + 1u, command);
    }
    const ecs::Entity camera = check.Entity(check.Selection().Primary());
    check.Expect(check.World().Has<ecs::CameraComponent>(camera), "the camera has its component");
    for (int i = 0; i < 5; ++i) {
      check.Run("edit.undo");
    }
  });
  // The camera's pose is kept per scene file. Opening drops what is not saved, such as meshes, so
  // this comes last.
  check.Then([&check] {
    check.Expect(check.app->Query<SceneDocument>()->SaveAs(kSceneFile).has_value(),
                 "the scene saves");
  });
  check.Wait(2);
  check.Then([&check] {
    check.viewport->Camera(0) = EditorCamera({5.0f, 1.0f, 5.0f}, 1.0f, -0.3f, 6.0f);
    check.eye = check.viewport->Camera(0).Position();
  });
  check.Wait(2);
  check.Then([&check] { check.app->Query<SceneDocument>()->New(); });
  check.Wait(3);
  check.Then([&check] {
    check.Expect(check.viewport->Camera(0).Position() != check.eye,
                 "a new scene starts from the default view");
    check.Expect(check.app->Query<SceneDocument>()->Open(kSceneFile).has_value(),
                 "the scene opens again");
  });
  check.Wait(3);
  check.Then([&check] {
    check.Expect(check.viewport->Camera(0).Position() == check.eye,
                 "and shows the view it was left with");
    size_t lights = 0u;
    size_t cameras = 0u;
    for ([[maybe_unused]] auto [entity, light] : check.World().View<const ecs::LightComponent>()) {
      ++lights;
    }
    for ([[maybe_unused]] auto [entity, lens] : check.World().View<const ecs::CameraComponent>()) {
      ++cameras;
    }
    check.Expect(lights == 3u && cameras == 1u, "lights and cameras are in the scene file");
  });
  check.Then(
      [&check] { std::printf("interact: %u passed, %u failed\n", check.passed, check.failed); });
}

void WriteText(const std::filesystem::path &path, const char *text) {
  std::ofstream(path, std::ios::binary) << text;
}

[[nodiscard]] size_t Meshes(const Check &check) {
  size_t count = 0u;
  for ([[maybe_unused]] auto [entity, mesh, drawn] :
       check.World().View<const ecs::MeshAssetComponent, const ecs::RenderMeshRefComponent>()) {
    ++count;
  }
  return count;
}

/// Whether the entity is drawn with a material of about this color.
[[nodiscard]] bool Colored(const Check &check, EditId id, const glm::vec3 &color) {
  const auto *mesh = check.World().TryGetConst<ecs::RenderMeshRefComponent>(check.Entity(id));
  const gfx_3d::GpuMaterial *material =
      mesh != nullptr ? check.viewport->Scene().GetMaterial(mesh->material) : nullptr;
  return material != nullptr && glm::distance(glm::vec3(material->base_color), color) < 0.01f;
}

/// Drags the file from the window "Source" onto a point of the world.
void DragFile(Check &check, const char *file, const glm::vec3 &to) {
  check.Then([&check, file] { check.dragged = file; });
  check.Wait(2);
  check.Grab(
      [] {
        return ImVec2(ImGui::FindWindowByName("Source")->DC.CursorStartPos.x + 20.0f,
                      ImGui::FindWindowByName("Source")->DC.CursorStartPos.y + 8.0f);
      },
      {0.0f, 40.0f});
  check.Move([&check, to] { return check.At(to); });
  check.Wait(2);
  check.Button(ImGuiMouseButton_Left, false);
  check.Then([&check] { check.dragged.clear(); });
}

void Models(Check &check) {
  const std::filesystem::path root =
      std::filesystem::path(kSceneFile).parent_path() / "viewport_render_check_models";
  std::filesystem::remove_all(root);
  const std::string project = root.generic_string();
  ProjectManager &projects = *check.app->Query<ProjectManager>();
  check.Expect(projects.Create(project + "/a", "check.a").has_value() &&
                   projects.Create(project + "/b", "check.b").has_value() &&
                   projects.Open(project + "/a").has_value(),
               "the temporary projects are made");
  WriteText(root / "a/two.obj", kTwoObj);
  WriteText(root / "a/two.mtl", kTwoMtl);
  WriteText(root / "a/crate.obj", kCrateObj);
  WriteText(root / "a/red.mat.json", R"({"base_color": [0.8, 0.05, 0.05, 1.0]})");
  WriteText(root / "a/blue.mat.json", R"({"base_color": [0.05, 0.1, 0.8, 1.0]})");
  WriteText(root / "a/bad.obj", "v 0 0 0\nf 1 2 3\n");

  const glm::vec3 crate(-2.0f, 0.5f, 0.0f);
  const glm::vec3 spot(1.0f, 0.0f, 2.0f);
  check.Wait(30);
  check.Then([&check, crate] {
    check.box = Make(check, "crate", {.position = crate});
    const ecs::Entity entity = check.Entity(check.box);
    check.World().Add<ecs::MeshAssetComponent>(
        entity, ecs::MeshAssetComponent{.mesh = "crate.obj", .material = "red.mat.json"});
    check.Run("create.cube");
    check.sphere = check.Selection().Primary();
    check.Expect(check.World().Has<ecs::MeshAssetComponent>(check.Entity(check.sphere)),
                 "Create Cube makes an entity with a mesh");
  });
  check.WaitFor(60, [&check] {
    return Meshes(check) == 2u && Colored(check, check.box, {0.8f, 0.05f, 0.05f});
  });
  check.Then([&check] {
    check.Expect(Meshes(check) == 2u && Colored(check, check.box, {0.8f, 0.05f, 0.05f}),
                 "a mesh file, its material and a unit shape are loaded");
    check.history = check.Undo().Position();
  });
  DragFile(check, "two.obj", spot);
  check.WaitFor(90, [&check] { return Meshes(check) == 4u; });
  check.Then([&check, spot] {
    const EditId root_id = check.Selection().Primary();
    const bool named = !check.Selection().IsEmpty() &&
                       check.World().GetConst<ecs::NameComponent>(check.Entity(root_id)).Get() ==
                           std::string_view("two");
    check.Expect(named && Meshes(check) == 4u && check.Undo().Position() == check.history + 1u,
                 "a dropped file with two submeshes is a parent with two children, one step");
    check.Expect(named && glm::distance(check.Pose(root_id).position, spot) < 0.05f,
                 "it stands on the ground where it was dropped");
    check.history = check.Undo().Position();
  });
  DragFile(check, "blue.mat.json", crate);
  check.WaitFor(30, [&check] { return Colored(check, check.box, {0.05f, 0.1f, 0.8f}); });
  check.Then([&check] {
    check.Expect(Colored(check, check.box, {0.05f, 0.1f, 0.8f}) &&
                     check.Undo().Position() == check.history + 1u,
                 "a dropped material is assigned, one step");
    check.Selection().Set(check.box);
  });
  check.Wait(100); // The picture is taken here.
  check.Then(
      [root] { WriteText(root / "a/blue.mat.json", R"({"base_color": [0.05, 0.6, 0.6, 1.0]})"); });
  check.WaitFor(100, [&check] { return Colored(check, check.box, {0.05f, 0.6f, 0.6f}); });
  check.Then([&check] {
    check.Expect(Colored(check, check.box, {0.05f, 0.6f, 0.6f}), "a changed material is reloaded");
    const EditId bad = Make(check, "bad", {.position = {0.0f, 3.0f, 0.0f}});
    check.World().Add<ecs::MeshAssetComponent>(check.Entity(bad),
                                               ecs::MeshAssetComponent{.mesh = "bad.obj"});
  });
  const auto reported = [&check] {
    return std::ranges::count(check.app->Query<Notifications>()->Active(), "load:bad.obj",
                              &Notice::key) == 1;
  };
  check.WaitFor(40, reported);
  check.Then(
      [&check, reported] { check.Expect(reported(), "a file that does not load is reported"); });
  DragFile(check, "two.obj", {0.0f, 0.0f, -2.0f});
  check.Then([&check, project] {
    check.history = check.World().EntityCount();
    check.Expect(check.app->Query<ProjectManager>()->Open(project + "/b").has_value(),
                 "another project opens while files are loading");
    check.app->Query<SceneDocument>()->New();
    check.Run("create.sphere");
  });
  check.WaitFor(45, [&check] { return Meshes(check) == 1u; });
  check.Then([&check] {
    check.Expect(check.World().EntityCount() == 1u && Meshes(check) == 1u,
                 "and unit shapes load after it");
    std::printf("models: %u passed, %u failed\n", check.passed, check.failed);
  });
}

void BuildMany(Check &check) {
  gfx_3d::GpuScene &scene = check.viewport->Scene();
  const auto box =
      scene.UploadMesh(check.app->Query<GraphicsServices>()->device, assets::MakeBoxMesh());
  const auto gray = scene.CreateMaterial({.base_color = {0.5f, 0.5f, 0.5f, 1.0f}});
  if (!box || !gray) {
    std::printf("no boxes\n");
    return;
  }
  for (u32 i = 0u; i < 10'500u; ++i) {
    const ecs::Entity entity = check.World().Create();
    const glm::vec3 position(static_cast<f32>(i % 100u) - 50.0f, 0.5f + static_cast<f32>(i % 7u),
                             -static_cast<f32>(i / 100u));
    check.World().Add<ecs::TransformComponent>(entity,
                                               ecs::TransformComponent{.position = position});
    check.World().Add<ecs::WorldTransformComponent>(entity);
    if (i % 21u == 0u) {
      check.World().Add<ecs::RenderMeshRefComponent>(
          entity, ecs::RenderMeshRefComponent{.mesh = *box, .material = *gray});
    }
  }
}

void Setup(Check &check) {
  const std::string &scene = check.scene;
  if (scene == "empty" || scene == "models") {
    return;
  }
  if (scene == "nolight") {
    (void)Shape(check, "box", assets::MakeBoxMesh(), {.base_color = {0.8f, 0.3f, 0.12f, 1.0f}},
                {.position = {-1.0f, 0.5f, 0.0f}, .rotation = Turned(20.0f, 0.0f)});
    (void)Shape(check, "sphere", assets::MakeSphereMesh(0.65f, 48, 32),
                {.base_color = {0.5f, 0.5f, 0.5f, 1.0f}}, {.position = {0.8f, 0.65f, 0.0f}});
    check.Selection().Clear();
    return;
  }
  if (scene == "gray") {
    BuildGray(check);
    return;
  }
  BuildScene(check);
  if (scene == "perf_many") {
    BuildMany(check);
  } else if (scene == "select") {
    check.Selection().Set(check.box);
  } else if (scene == "hidden") {
    // Along the row of shapes, so that the cylinder is in front of the others.
    check.viewport->Camera(0) =
        EditorCamera({0.0f, 0.6f, -0.1f}, glm::radians(78.0f), glm::radians(-8.0f), 7.0f);
    const std::array<EditId, 2> both{check.sphere, check.box};
    check.Selection().Set(both);
  } else if (scene == "lights") {
    const std::array<EditId, 2> both{check.camera, check.spot};
    check.Selection().Set(both);
  } else if (scene == "split" || scene == "perf2") {
    check.Selection().Set(check.box);
    check.Run("viewport.split");
    if (scene == "split") {
      check.viewport->Camera(1) = EditorCamera(glm::vec3(0.0f), 0.0f, glm::radians(-90.0f), 11.0f);
    }
  } else if (scene == "unlit") {
    check.viewport->Shading(0) = ShadingMode::Unlit;
  } else if (scene == "ao") {
    check.viewport->Shading(0) = ShadingMode::AmbientOcclusion;
  } else if (scene == "wireframe") {
    check.viewport->Shading(0) = ShadingMode::Wireframe;
    check.Selection().Set(check.sphere);
  }
}

void Measure(Check &check) {
  if (check.frame < kPerfWarmup) {
    return;
  }
  check.last = Clock::now();
  if (check.frame == kPerfWarmup) {
    check.start = check.last;
    return;
  }
  ++check.timed;
  for (const rhi::GpuPassTiming &pass :
       check.app->Query<GraphicsServices>()->render.LastGpuTimings()) {
    check.timings[pass.name] += pass.gpu_ms;
  }
}

void PrintMeasures(const Check &check) {
  if (check.timed == 0u) {
    return;
  }
  const f64 seconds = std::chrono::duration<f64>(check.last - check.start).count();
  const ScreenRect area = check.viewport->PictureArea(0);
  const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
  const ImVec2 window = ImGui::GetIO().DisplaySize;
  std::printf("window %.0fx%.0f, first picture %.0fx%.0f pixels\n", window.x * density.x,
              window.y * density.y, area.Width() * density.x, area.Height() * density.y);
  std::printf("%u frames, %.1f fps, viewport %.3f ms of CPU time a frame\n", check.timed,
              check.timed / seconds, check.viewport_ms / check.timed);
  std::vector<std::pair<f64, std::string>> passes;
  f64 total = 0.0;
  for (const auto &[name, sum] : check.timings) {
    passes.emplace_back(sum / check.timed, name);
    total += sum / check.timed;
  }
  std::ranges::sort(passes, std::ranges::greater{});
  std::printf("GPU %.2f ms a frame\n", total);
  for (const auto &[ms, name] : passes) {
    std::printf("  %6.3f ms  %s\n", ms, name.c_str());
  }
}

void Drive(Check &check) {
  ++check.frame;
  if (check.frame == kSetupFrame) {
    test::ShieldInput();
    Setup(check);
  }
  if (check.frame == kSetupFrame + 2u) {
    if (check.scene == "menu") {
      check.Wait(kScriptFrame);
      check.Click([&check] { return check.Pill(236.0f); });
      check.Move([] { return Check::Entry(1); });
    } else if (check.scene == "woken") {
      check.Wait(220);
      check.Move([&check] { return check.Pill(20.0f); });
    } else if (check.scene == "split") {
      DragDivider(check);
    } else if (check.scene == "models") {
      Models(check);
    } else if (check.scene == "interact") {
      check.Wait(kScriptFrame);
      Interactions(check);
    }
  }
  if (check.frame == kScriptFrame && check.scene == "gray") {
    const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
    for (const f32 x : {-1.5f, 1.5f}) {
      const ImVec2 at = check.At({x + 0.3f, 0.4f, 0.1f});
      std::printf("probe %.0f %.0f expect %d\n", at.x * density.x, at.y * density.y,
                  x < 0.0f ? 206 : 129);
    }
  }
  if (check.scene == "tabs" && check.frame >= kScriptFrame) {
    const ImGuiWindow *viewport = ImGui::FindWindowByName("Viewport###viewport");
    if (check.frame == kScriptFrame && viewport != nullptr) {
      ImGui::DockBuilderDockWindow("Second", viewport->DockId);
    }
    ImGui::Begin("Second", nullptr, ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::End();
  }
  if (!check.dragged.empty()) {
    ImGui::SetNextWindowPos({check.viewport->PictureArea(0).min.x + 20.0f,
                             check.viewport->PictureArea(0).min.y + 20.0f});
    ImGui::Begin("Source", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::Button(check.dragged.c_str());
    if (ImGui::BeginDragDropSource()) {
      ImGui::SetDragDropPayload(kAssetPayload, check.dragged.c_str(), check.dragged.size() + 1u);
      ImGui::TextUnformatted(check.dragged.c_str());
      ImGui::EndDragDropSource();
    }
    ImGui::End();
  }
  if (check.scene.starts_with("perf")) {
    Measure(check);
  }
  if (check.step < check.script.size()) {
    // A step may append to the script, which would move the one that runs.
    const std::function<void()> action = check.script[check.step++];
    test::Script(action);
  }
}

VoidResult Activate(App &app) {
  MOSAIC_TRY_ASSIGN(Check * check, app.EmplaceResource<Check>());
  check->app = &app;
  check->viewport = app.Query<Viewport>();
  const char *scene = std::getenv("EDITOR_CHECK_SCENE");
  check->scene = scene != nullptr ? scene : "lit";
  // Puts a clock around the panel's draw.
  UiRegistry &panels = *app.Query<UiRegistry>();
  PanelDesc panel = *panels.FindPanel("viewport");
  panels.RemovePanel("viewport");
  panel.draw = [check, draw = std::move(panel.draw)](UiFrame &frame) {
    const Clock::time_point start = Clock::now();
    draw(frame);
    if (check->frame > kPerfWarmup) {
      check->viewport_ms += std::chrono::duration<f64, std::milli>(Clock::now() - start).count();
    }
  };
  MOSAIC_TRY(panels.AddPanel(std::move(panel)));
  return app.Query<UiRegistry>()->AddOverlay(
      {.id = "check", .order = 100, .draw = [check](UiFrame &) { Drive(*check); }});
}

VoidResult Deactivate(App &app) {
  PrintMeasures(*app.Query<Check>());
  app.Query<UiRegistry>()->RemoveOverlay("check");
  app.RemoveResource<Check>();
  return {};
}

} // namespace

int main(int argc, char **argv) {
  std::vector<ModuleDesc> modules{EditorCoreModule(), EditorViewportModule(),
                                  ModuleDesc{.id = "check.viewport",
                                             .version = {0, 1, 0},
                                             .host_api = HostApiRange(),
                                             .deps = {{.id = "editor.viewport"}},
                                             .activate = &Activate,
                                             .deactivate = &Deactivate}};
  // Only there, because its panel takes room from the view.
  if (const char *scene = std::getenv("EDITOR_CHECK_SCENE");
      scene != nullptr && std::string_view(scene) == "models") {
    modules.push_back(EditorAssetsModule());
  }
  return RunEditor(argc, argv, modules);
}
