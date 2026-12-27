// A program to look at, not a CTest test: the editor with play mode and a scene of shapes that
// fall. Takes the options of mosaic_editor. The environment variable PLAY_CHECK_SCENE picks the
// state:
//   editing (default)      before anything plays
//   playing, paused        some way down; the buttons in the picture work the clock
//   stopped                after playing: must be the same picture as editing at the same frame
//   ask, loaded            the question before a project's code runs; after it was answered
//   collider               a ball on a drum, which collide by their meshes, from a saved scene
//   building, failed       the build of a project's code with its output shown
// Prints how high the shapes are and what each frame of a playing scene costs.

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/animation/module.hpp>
#include <mosaic/app/app.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/audio/module.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/module.hpp>

#include "host/editor_host.hpp"
#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_inspector/inspector_module.hpp"
#include "modules/editor_outliner/outliner_module.hpp"
#include "modules/editor_play/game_library.hpp"
#include "modules/editor_play/play_module.hpp"
#include "modules/editor_viewport/viewport.hpp"
#include "modules/editor_viewport/viewport_module.hpp"
#include "scripted_input.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;
using Clock = std::chrono::steady_clock;

[[nodiscard]] bool UsesProject(const std::string &scene) {
  return scene == "ask" || scene == "loaded" || scene == "building" || scene == "failed";
}

struct Check {
  std::string scene{};
  App *app = nullptr;
  u32 frame = 0u;
  std::vector<EditId> boxes{};
  Clock::time_point last{};
  f64 longest = 0.0;

  template <typename T> [[nodiscard]] T &Get() const { return *app->Query<T>(); }

  EditId Shape(const char *name, const assets::LoadedMesh &mesh, glm::vec4 color,
               glm::vec3 position, glm::vec3 half, bool moves) {
    const EditContext ctx{Get<SceneDocument>(), Get<EntityDirectory>(), Get<SelectionService>(),
                          Get<serialize::TypeRegistry>()};
    if (!Get<UndoStack>().Execute(
            MakeCreateEntity(ctx, {.name = name, .pose = {.position = position}}))) {
      return EditId::None;
    }
    gfx_3d::GpuScene &scene = Get<Viewport>().Scene();
    const auto uploaded = scene.UploadMesh(Get<GraphicsServices>().device, mesh);
    const auto material = scene.CreateMaterial({.base_color = color, .roughness = 0.6f});
    const EditId id = Get<SelectionService>().Primary();
    ecs::World &world = Get<SceneDocument>().World();
    const ecs::Entity entity = Get<EntityDirectory>().Resolve(id);
    if (uploaded && material) {
      world.Add<ecs::RenderMeshRefComponent>(
          entity, ecs::RenderMeshRefComponent{.mesh = *uploaded, .material = *material});
    }
    ecs::ColliderComponent collider;
    collider.half_extents = half;
    world.Add<ecs::ColliderComponent>(entity, collider);
    world.Add<ecs::RigidbodyComponent>(
        entity, ecs::RigidbodyComponent{.motion_type = moves ? ecs::MotionType::Dynamic
                                                             : ecs::MotionType::Static});
    return id;
  }

  void Build() {
    (void)Shape("Floor", assets::MakeBoxMesh(10.0f, 0.2f, 10.0f), {0.7f, 0.72f, 0.75f, 1.0f},
                {0.0f, -0.1f, 0.0f}, {5.0f, 0.1f, 5.0f}, false);
    const std::array colors{glm::vec4(0.9f, 0.45f, 0.15f, 1.0f), glm::vec4(0.1f, 0.6f, 0.5f, 1.0f),
                            glm::vec4(0.35f, 0.45f, 0.9f, 1.0f)};
    for (u32 i = 0u; i < 6u; ++i) {
      const f32 step = static_cast<f32>(i);
      boxes.push_back(Shape("Crate", assets::MakeBoxMesh(0.8f, 0.8f, 0.8f), colors[i % 3u],
                            {0.28f * static_cast<f32>(i % 3u) - 0.3f, 1.5f + 1.1f * step, 0.0f},
                            glm::vec3(0.4f), true));
      // Every second one is drawn the way that scenes name their meshes.
      if (i % 2u == 1u) {
        ecs::World &world = Get<SceneDocument>().World();
        const ecs::Entity entity = Get<EntityDirectory>().Resolve(boxes.back());
        world.Remove<ecs::RenderMeshRefComponent>(entity);
        world.Add<ecs::MeshAssetComponent>(entity, ecs::MeshAssetComponent{.mesh = "shape:box"});
        world.Get<ecs::ColliderComponent>(entity).half_extents = glm::vec3(0.5f);
      }
    }
    Get<SelectionService>().Set(boxes.back());
  }

  /// A ball above a drum, both with colliders that the commands make from their meshes, in a scene
  /// that has been saved and opened again.
  void BuildColliders() {
    const EditContext ctx{Get<SceneDocument>(), Get<EntityDirectory>(), Get<SelectionService>(),
                          Get<serialize::TypeRegistry>()};
    const auto add = [&](const char *name, const char *mesh, const LocalPose &pose, bool moves) {
      if (!Get<UndoStack>().Execute(MakeCreateEntity(ctx, {.name = name, .pose = pose}))) {
        return;
      }
      ecs::World &world = Get<SceneDocument>().World();
      const ecs::Entity entity = Get<EntityDirectory>().Resolve(Get<SelectionService>().Primary());
      world.Add<ecs::MeshAssetComponent>(entity, ecs::MeshAssetComponent{.mesh = mesh});
      if (moves) {
        world.Add<ecs::RigidbodyComponent>(entity); // the command gives the drum one that stands
      }
      Run(moves ? "collider.convex" : "collider.mesh");
    };
    add("Drum", "shape:cylinder", {.position = {0.0f, 0.5f, 0.0f}, .scale = {3.0f, 1.0f, 3.0f}},
        false);
    add("Ball", "shape:sphere", {.position = {0.2f, 3.0f, 0.0f}}, true);
    const auto file = (std::filesystem::temp_directory_path() / "play_check_collider.scene.json")
                          .generic_string();
    const VoidResult saved = Get<SceneDocument>().SaveAs(file);
    const VoidResult opened = saved ? Get<SceneDocument>().Open(file) : saved;
    std::printf("saved and opened: %s\n", opened ? "yes" : opened.error().message.c_str());
    ecs::World &world = Get<SceneDocument>().World();
    for (const ecs::Entity entity : world.Entities()) {
      if (const auto *mesh = world.TryGetConst<ecs::MeshColliderComponent>(entity)) {
        std::printf("a collider of %zu points and %zu triangles\n", mesh->vertices.size(),
                    mesh->indices.size() / 3u);
        boxes.push_back(Get<EntityDirectory>().IdOf(entity));
      }
    }
    if (!boxes.empty()) {
      Get<SelectionService>().Set(boxes.front());
    }
  }

  void Run(const char *command) const {
    if (const auto ran = Get<CommandRegistry>().Run(*app, command); !ran) {
      std::printf("%s: %s\n", command, ran.error().message.c_str());
    }
  }
  void Print(const char *when) const {
    std::printf("%s, heights:", when);
    for (const EditId id : boxes) {
      const ecs::Entity entity = Get<EntityDirectory>().Resolve(id);
      std::printf(
          " %.3f",
          Get<SceneDocument>().World().GetConst<ecs::TransformComponent>(entity).position.y);
    }
    std::printf("\n");
  }

  /// Clicks a button in the pill at the picture's top, the first being 0.
  void Click(u32 since, u32 at, u32 button) const {
    const ScreenRect area = Get<Viewport>().PictureArea(0);
    const f32 scale = ImGui::GetStyle().FontScaleMain;
    const ImVec2 center(0.5f * (area.min.x + area.max.x) +
                            28.0f * scale * (static_cast<f32>(button) - 1.0f),
                        area.min.y + 28.0f * scale);
    test::Script([&] {
      ImGuiIO &io = ImGui::GetIO();
      if (since == at) {
        io.AddMousePosEvent(center.x, center.y);
      } else if (since == at + 2u || since == at + 3u) {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, since == at + 2u);
      }
    });
  }

  void Drive() {
    ++frame;
    const Clock::time_point now = Clock::now();
    if (Get<SceneDocument>().Play() == PlayMode::Playing && frame > 40u) {
      longest = std::max(longest, std::chrono::duration<f64, std::milli>(now - last).count());
    }
    last = now;
    if (frame == 3u) {
      test::ShieldInput();
      if (scene == "collider") {
        BuildColliders();
      } else if (!UsesProject(scene)) {
        Build();
      }
      Print("built");
    }
    if ((scene == "building" || scene == "failed") && frame == 30u) {
      Get<GameLibrary>().Answer(true);
      Run("game.build");
      if (scene == "building") {
        Run("game.output"); // a failure opens it by itself
      }
    }
    if ((scene == "building" || scene == "failed") && frame == 90u) {
      std::printf("the build command is '%s'\n",
                  Get<CommandRegistry>().Find("game.build")->title.c_str());
    }
    if (scene == "collider" && frame == 30u) {
      Run("play.toggle");
    }
    if (scene == "collider" && frame == 150u) {
      Print("landed");
    }
    if (scene == "playing" || scene == "paused" || scene == "stopped") {
      if (frame == 30u) {
        Run("play.toggle");
      }
      if (scene != "playing") {
        Click(frame, 60u, 0u);
      }
      if (frame == 70u) {
        Print("after 40 frames");
      }
      if (scene == "paused") {
        Click(frame, 80u, 1u);
        if (frame == 90u) {
          Print("one step later");
        }
      }
      if (scene == "stopped") {
        Click(frame, 80u, 2u);
        if (frame == 90u) {
          Print("stopped");
          test::Script([] { ImGui::GetIO().AddMousePosEvent(-1.0f, -1.0f); });
        }
      }
    }
    if (scene == "loaded" && frame >= 100u && frame <= 103u) {
      // The right one of the two buttons at the bottom of the question.
      const ImGuiWindow *question = nullptr;
      for (const ImGuiPopupData &popup : ImGui::GetCurrentContext()->OpenPopupStack) {
        question = popup.Window;
      }
      test::Script([&] {
        ImGuiIO &io = ImGui::GetIO();
        if (frame == 100u && question != nullptr) {
          io.AddMousePosEvent(question->Pos.x + 0.75f * question->Size.x,
                              question->Pos.y + question->Size.y -
                                  36.0f * ImGui::GetStyle().FontScaleMain);
        } else if (frame > 101u) {
          io.AddMouseButtonEvent(ImGuiMouseButton_Left, frame == 102u);
        }
      });
    }
    if (scene == "loaded" && frame == 110u) {
      const auto *type = Get<serialize::TypeRegistry>().Find("game.spinner");
      std::printf("the game's component is %s\n", type != nullptr ? "there" : "missing");
    }
  }
};

VoidResult Activate(App &app) {
  MOSAIC_TRY_ASSIGN(Check * check, app.EmplaceResource<Check>());
  check->app = &app;
  const char *scene = std::getenv("PLAY_CHECK_SCENE");
  check->scene = scene != nullptr ? scene : "editing";
  return app.Query<UiRegistry>()->AddOverlay(
      {.id = "check", .order = 100, .draw = [check](UiFrame &) { check->Drive(); }});
}

VoidResult Deactivate(App &app) {
  std::printf("longest frame while playing: %.1f ms\n", app.Query<Check>()->longest);
  app.Query<UiRegistry>()->RemoveOverlay("check");
  app.RemoveResource<Check>();
  return {};
}

// A project whose game.json names a copy of the test library.
[[nodiscard]] std::string WriteProject(const std::string &scene) {
  namespace fs = std::filesystem;
  const fs::path dir = PathFromUtf8<fs::path>(EDITOR_CHECK_PROJECT);
  std::error_code ec;
  fs::create_directories(dir, ec);
  std::ofstream(dir / "pack.json")
      << R"({"id": "harbor", "version": "1.0.0", "deps": [{"id": "engine"}]})";
  const bool failing = scene == "failed";
  std::ofstream(dir / "game.json")
      << R"({"library": ")" << (scene == "building" || failing ? "out/game.dll" : "game.dll")
      << R"(", "build": [[")" << EDITOR_CHECK_CMAKE << R"(", "-P", "build.cmake"]]})";
  std::ofstream script(dir / "build.cmake");
  script << R"cmake(function(say text)
  message("${text}")
endfunction()
foreach(step RANGE 1 30)
  say("[${step}/32] Building CXX object CMakeFiles/game.dir/part_${step}.cpp.obj")
endforeach()
say("src/spinner.cpp:14:7: warning: unused variable 'turns' [-Wunused-variable]")
)cmake";
  if (failing) {
    script << "say(\"src/spinner.cpp:21:3: error: use of undeclared identifier 'speeed'\")\n"
              "say(\"ninja: build stopped: subcommand failed.\")\n"
              "message(FATAL_ERROR \"compilation failed\")\n";
  } else {
    script << "execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 60)\n";
  }
  fs::copy_file(PathFromUtf8<fs::path>(EDITOR_CHECK_GAME), dir / "game.dll",
                fs::copy_options::overwrite_existing, ec);
  if (ec) {
    std::printf("the project is not written: %s\n", ec.message().c_str());
  }
  return EDITOR_CHECK_PROJECT;
}

} // namespace

int main(int argc, char **argv) {
  const char *scene = std::getenv("PLAY_CHECK_SCENE");
  std::vector<const char *> args(argv, argv + argc);
  std::string project;
  if (scene != nullptr && UsesProject(scene)) {
    project = WriteProject(scene);
    args.push_back("--project");
    args.push_back(project.c_str());
  }
  const std::array modules{EditorCoreModule(),
                           animation::MakeAnimationModuleDesc(),
                           physics::MakePhysicsModuleDesc(),
                           audio::MakeAudioModuleDesc(false),
                           EditorViewportModule(),
                           EditorOutlinerModule(),
                           EditorInspectorModule(),
                           EditorPlayModule(),
                           ModuleDesc{.id = "check.play",
                                      .version = {0, 1, 0},
                                      .host_api = HostApiRange(),
                                      .deps = {{.id = "editor.viewport"}, {.id = "editor.play"}},
                                      .activate = &Activate,
                                      .deactivate = &Deactivate}};
  return RunEditor(static_cast<int>(args.size()), args.data(), modules);
}
