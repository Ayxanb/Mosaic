// A program to look at, not a CTest test: the editor with the graph panels. Takes the options of
// mosaic_editor. The environment variable GRAPHS_CHECK_SCENE picks what is shown:
//   graph (default)  a locomotion graph with a blend space, one node selected
//   states           the states of its machine, in a transition, with a transition selected
//   running          the graph while the selected entity runs it
//   problems         a graph with problems, the mouse on a marked node
//   add              the list to add a node, searched
//   tree             a behavior tree with a running branch
//   none             no graph open
//   edit             a script of the mouse and keys; prints whether each step did what it should
//   big              two hundred nodes; prints the time per frame
//   hidden           the big graph is open, in a workspace without the panels; prints the time
//   material         a material with a missing texture, on a sphere in the view
//   material_edit    a script: drag a value, link textures, undo, save; prints each verdict
// Prints the CPU time that the panel takes.

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/ai/behavior_tree.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/module.hpp>
#include <mosaic/app/app.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>

#include "host/editor_host.hpp"
#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_assets/assets_module.hpp"
#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_ai_debug/ai_debug_module.hpp"
#include "modules/editor_ai_debug/behavior_tree_panel.hpp"
#include "modules/editor_anim_graph/anim_graph_module.hpp"
#include "modules/editor_anim_graph/anim_graph_panel.hpp"
#include "modules/editor_anim_graph/graph_layout.hpp"
#include "modules/editor_material/material_module.hpp"
#include "modules/editor_material/material_panel.hpp"
#include "modules/editor_outliner/outliner_module.hpp"
#include "modules/editor_viewport/viewport_module.hpp"
#include "scripted_input.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;
using namespace mosaic::animation;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr const char *kFile = "animations/hero.animgraph";

// The graph of a character that idles, walks, runs and jumps.
[[nodiscard]] GraphContent MakeLocomotion() {
  GraphContent content = MakeEmptyGraph();
  AnimGraphAsset &graph = content.asset;
  graph.variables = {{"speed", VarType::Float, {}},
                     {"grounded", VarType::Bool, {1.0f, 0.0f, 0.0f, 0.0f}},
                     {"jump", VarType::Trigger, {}},
                     {"aim", VarType::Float, {}},
                     {"look_target", VarType::Vec3, {0.0f, 1.6f, 4.0f, 0.0f}}};
  graph.masks = {{"upper_body", 0.0f, {{"spine", 1.0f, true}}}};
  const u32 move = AddNode(content, {}, NodeKind::BlendSpace1D, {});
  graph.nodes[move].name = "Walk and run";
  graph.nodes[move].x_var = "speed";
  graph.nodes[move].samples_1d = {{"Idle", 0.0f}, {"Walk", 1.4f}, {"Run", 4.5f}};
  const u32 jump = AddNode(content, {}, NodeKind::ClipSampler, {});
  graph.nodes[jump].clip = "Jump";
  graph.nodes[jump].loop = false;
  const u32 fall = AddNode(content, {}, NodeKind::ClipSampler, {});
  graph.nodes[fall].clip = "Fall";
  const u32 machine = AddNode(content, {}, NodeKind::StateMachine, {});
  graph.nodes[machine].name = "Locomotion";
  const u32 aim = AddNode(content, {}, NodeKind::ClipSampler, {});
  graph.nodes[aim].clip = "Aim";
  const u32 layers = AddNode(content, {}, NodeKind::LayeredBlend, {});
  graph.nodes[layers].layers[0] = {"upper_body", "aim", false};
  const u32 look = AddNode(content, {}, NodeKind::LookAt, {});
  graph.nodes[look].joint_a = "head";
  graph.nodes[look].target_var = "look_target";
  const GraphPath states = GraphPath{}.Into(machine);
  for (const char *name : {"Ground", "Jump", "Fall"}) {
    const u32 state = AddState(content, states, {});
    graph.nodes[machine].states[state].name = name;
  }
  (void)AddTransition(content, states, 0u, 1u);
  (void)AddTransition(content, states, 1u, 2u);
  (void)AddTransition(content, states, 2u, 0u);
  (void)AddTransition(content, states, TransitionDesc::kAnyState, 2u);
  std::vector<TransitionDesc> &transitions = graph.nodes[machine].transitions;
  transitions[0].conditions = {{"jump", Compare::TriggerSet, 0.0f},
                               {"speed", Compare::GreaterEqual, 0.0f}};
  transitions[0].duration = 0.4f;
  transitions[1].exit_time = 0.8f;
  transitions[2].conditions = {{"grounded", Compare::IsTrue, 0.0f}};
  transitions[3].conditions = {{"grounded", Compare::IsFalse, 0.0f}};
  (void)Connect(content, {}, move, machine, 0u);
  (void)Connect(content, {}, jump, machine, 1u);
  (void)Connect(content, {}, fall, machine, 2u);
  (void)Connect(content, {}, machine, layers, 0u);
  (void)Connect(content, {}, aim, layers, 1u);
  (void)Connect(content, {}, layers, look, 0u);
  (void)Connect(content, {}, look, graph.result_node, 0u);
  return content;
}

[[nodiscard]] GraphContent MakeBig() {
  GraphContent content = MakeEmptyGraph();
  u32 previous = kNoNode;
  for (u32 i = 0u; i < 199u; ++i) {
    const bool clip = i % 2u == 0u;
    const u32 id = AddNode(content, {}, clip ? NodeKind::ClipSampler : NodeKind::Blend, {});
    if (!clip) {
      (void)Connect(content, {}, id - 1u, id, 0u);
      if (previous != kNoNode && i % 9u != 0u) {
        (void)Connect(content, {}, previous, id, 1u);
      }
      previous = id;
    }
  }
  return content;
}

constexpr const char *kMaterial = "materials/crate.mat.json";

// A checkerboard as an uncompressed 32 bit TGA file.
void WriteChecker(const fs::path &file, u8 red, u8 green, u8 blue, u32 cell) {
  constexpr u32 kSide = 64u;
  std::array<char, 18> header{};
  header[2] = 2;
  header[12] = static_cast<char>(kSide);
  header[14] = static_cast<char>(kSide);
  header[16] = 32;
  header[17] = 0x28;
  std::ofstream out(file, std::ios::binary);
  out.write(header.data(), header.size());
  for (u32 y = 0u; y < kSide; ++y) {
    for (u32 x = 0u; x < kSide; ++x) {
      const bool on = ((x / cell) + (y / cell)) % 2u == 0u;
      const std::array<char, 4> pixel{static_cast<char>(on ? blue : blue / 4u),
                                      static_cast<char>(on ? green : green / 4u),
                                      static_cast<char>(on ? red : red / 4u), '\xff'};
      out.write(pixel.data(), pixel.size());
    }
  }
}

struct Check {
  App *app = nullptr;
  std::string scene{};
  u32 frame = 0u;
  u32 panel_frames = 0u;
  Clock::duration in_panel{};
  Clock::duration in_update{};
  u32 failed = 0u;
  ImVec2 at{};
  u32 step_before = 0u;

  [[nodiscard]] AnimGraphPanel &Panel() const { return *app->Query<AnimGraphPanel>(); }
  [[nodiscard]] GraphDocument &Document() const { return Panel().Document(); }
  void Run(const char *command) const {
    if (const VoidResult ran = app->Query<CommandRegistry>()->Run(*app, command); !ran) {
      std::printf("%s: %s\n", command, ran.error().message.c_str());
    }
  }
  void Expect(bool right, const char *what) {
    std::printf("%s: %s\n", right ? "right" : "WRONG", what);
    std::fflush(stdout);
    failed += right ? 0u : 1u;
  }

  VoidResult Start() {
    const fs::path dir = PathFromUtf8<fs::path>(EDITOR_TEST_TMP) / scene;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    std::ofstream(dir / "pack.json")
        << R"({"id": "harbor", "version": "1.0.0", "deps": [{"id": "engine"}]})";
    MOSAIC_TRY(app->Query<ProjectManager>()->Open(PathArg(dir).Utf8()));
    Panel().Update(); // notices the other project

    SceneDocument &document = *app->Query<SceneDocument>();
    ecs::World &world = document.World();
    const ecs::Entity hero = world.Create();
    world.Add<ecs::NameComponent>(hero).Set("Hero");
    app->Query<SelectionService>()->Set(app->Query<EntityDirectory>()->IdOf(hero));
    if (scene == "tree") {
      const auto running = [](ai::BtContext &) { return ai::BtStatus::Running; };
      const auto no = [](ai::BtContext &) { return false; };
      const auto yes = [](ai::BtContext &) { return true; };
      ai::BehaviorTreeBuilder builder;
      builder.Selector().Name("Guard");
      builder.Sequence().Condition(no).Action(running).End();
      builder.Sequence().Condition(yes).Inverter().Condition(no).End();
      builder.UtilitySelector();
      builder.Option([](ai::BtContext &) { return 0.2f; }).Action(running).End();
      builder.Option([](ai::BtContext &) { return 0.9f; });
      builder.Sequence().Action([](ai::BtContext &) { return ai::BtStatus::Success; });
      builder.Name("Find a place that is far away");
      builder.Action(running).End().End().End().End();
      builder.Repeater().Action(running).End().End();
      ai::BehaviorTreeComponent component{.tree =
                                              std::make_shared<ai::BehaviorTree>(builder.Build())};
      component.blackboard.Set("alert", true);
      component.blackboard.Set("goal", glm::vec3(4.0f, 0.0f, -2.5f));
      ai::BtContext context{.world = &world, .entity = hero, .blackboard = &component.blackboard};
      (void)component.tree->Tick(context);
      world.Add<ai::BehaviorTreeComponent>(hero, std::move(component));
      return {};
    }
    if (scene == "none") {
      return {};
    }
    if (scene.starts_with("material")) {
      return StartMaterial(dir);
    }
    MOSAIC_TRY(Document().Create(*app->Query<ProjectManager>(), kFile));
    MOSAIC_TRY(Document().Edit("Fill", [this](GraphContent &content) -> VoidResult {
      content = scene == "big" || scene == "hidden" ? MakeBig() : MakeLocomotion();
      content.places = ArrangeGraph(content.asset);
      if (scene == "problems") {
        Disconnect(content, {}, 4u, 1u);
        content.asset.nodes[2].clip.clear();
        content.asset.nodes[7].target_var = "nothing";
      }
      return {};
    }));
    MOSAIC_TRY(Panel().Save());
    if (scene == "states" || scene == "running") {
      MOSAIC_TRY_ASSIGN(AnimGraphDef definition, Compile(Document().Asset()));
      ecs::AnimationGraphComponent graph;
      graph.graph_path = assets::AssetRef(kFile);
      graph.def = std::make_shared<const AnimGraphDef>(std::move(definition));
      graph.loaded = true;
      const assets::SkeletonAsset skeleton;
      Evaluate(*graph.def, graph.context, skeleton, {}, 0.0f);
      graph.context.SetFloat("speed", 2.2f);
      if (scene == "states") {
        graph.context.SetTrigger("jump");
      }
      Evaluate(*graph.def, graph.context, skeleton, {}, 0.05f);
      if (scene == "states") {
        Evaluate(*graph.def, graph.context, skeleton, {}, 0.2f);
      }
      world.Add<ecs::AnimationGraphComponent>(hero, std::move(graph));
    }
    if (scene == "states") {
      Document().SetLevel(GraphPath{}.Into(4u));
    }
    return {};
  }

  [[nodiscard]] MaterialPanel &Materials() const { return *app->Query<MaterialPanel>(); }

  VoidResult StartMaterial(const fs::path &dir) {
    fs::create_directories(dir / "textures");
    fs::create_directories(dir / "materials");
    WriteChecker(dir / "textures" / "checker.tga", 230, 150, 60, 8u);
    WriteChecker(dir / "textures" / "glow.tga", 40, 120, 255, 16u);
    std::ofstream(dir / kMaterial)
        << R"({"schema_version": 1, "roughness": 0.35, "albedo_map": "textures/checker.tga")"
        << (scene == "material" ? R"(, "height_map": "textures/gone.tga", "emissive_strength": 0.4,
                                     "emissive_map": "textures/glow.tga")"
                                : "")
        << "}";
    Materials().Update(); // notices the other project
    MOSAIC_TRY(Materials().Document().Open(*app->Query<ProjectManager>(), kMaterial));
    return {};
  }

  // The things that the material is seen on, once the scene's commands are there.
  void AddSphere() {
    Run("create.sun");
    Run("create.sphere");
    const EditId id = app->Query<SelectionService>()->Primary();
    ecs::World &world = app->Query<SceneDocument>()->World();
    const ecs::Entity entity = app->Query<EntityDirectory>()->Resolve(id);
    world.Get<ecs::MeshAssetComponent>(entity).material.path = kMaterial;
    Run("viewport.focus");
  }

  [[nodiscard]] ImVec2 PinAt(glm::vec2 node, f32 x, u32 row) const {
    return Materials().Canvas().ToScreen(
        node +
        glm::vec2(x, NodeMetrics::kTitle + NodeMetrics::kRow * (static_cast<f32>(row) + 0.5f)));
  }

  // The control of a value, by its row in the column beside the canvas.
  [[nodiscard]] ImVec2 ValueAt(u32 row) const {
    const ImGuiStyle &style = ImGui::GetStyle();
    const f32 scale = style.FontScaleMain;
    const ImVec2 max = Materials().Canvas().ScreenMax();
    const f32 top = Materials().Canvas().ScreenMin().y + 6.0f * scale + 4.0f * scale +
                    ImGui::GetTextLineHeight() + 4.0f * scale;
    return {max.x + 200.0f * scale,
            top + static_cast<f32>(row) * (ImGui::GetFrameHeight() + 4.0f * scale) +
                ImGui::GetFrameHeight() * 0.5f};
  }

  void EditMaterial() {
    const u32 since = frame < 60u ? 0u : frame - 60u;
    const u32 step = frame < 60u ? U32_MAX : since / 20u;
    const u32 part = since % 20u;
    MaterialDocument &document = Materials().Document();
    const MaterialContent &content = document.Content();
    switch (step) {
    case 0u: // drag the roughness
      if (part == 1u) {
        at = ValueAt(2u);
        Mouse(at);
      } else if (part == 3u) {
        Button(true);
      } else if (part >= 4u && part <= 8u) {
        Mouse({at.x + 12.0f * static_cast<f32>(part), at.y});
      } else if (part == 10u) {
        Button(false);
      } else if (part == 16u) {
        Expect(content.asset.roughness > 0.5f && document.History().Count() == 1u &&
                   document.IsDirty(),
               "a drag of a value is one step and leaves it unsaved");
      }
      break;
    case 1u: // drop a texture from outside on the emissive slot
      if (part >= 2u && part < 12u) {
        // Pressed beside the canvas, as a drag from the asset browser starts elsewhere.
        if (part == 2u) {
          Mouse({Materials().Canvas().ScreenMax().x + 4.0f, Materials().Canvas().ScreenMin().y});
        } else if (part == 3u) {
          Button(true);
        } else if (part == 6u) {
          Mouse(PinAt(content.material, 80.0f, 3u));
        } else if (part == 10u) {
          Button(false);
        }
        if (part >= 4u && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern)) {
          constexpr std::string_view path = "textures/glow.tga";
          ImGui::SetDragDropPayload(kAssetPayload, path.data(), path.size() + 1u);
          ImGui::EndDragDropSource();
        }
      } else if (part == 16u) {
        Expect(content.asset.emissive_map == "textures/glow.tga" && content.textures.size() == 2u,
               "a texture dropped on a slot links it");
      }
      break;
    case 2u: // a value that shows the emissive texture
      if (part == 2u) {
        Report(document.Edit("Glow", [](MaterialContent &changed) -> VoidResult {
          changed.asset.emissive_strength = 0.6f;
          return {};
        }));
      }
      break;
    case 3u: // drag a link from the first texture to the normal slot
      if (part == 1u) {
        Mouse(PinAt(content.textures[0].position, NodeMetrics::kWidth, 0u));
      } else if (part == 3u) {
        Button(true);
      } else if (part == 5u) {
        Mouse(PinAt(content.material, 0.0f, 1u));
      } else if (part == 8u) {
        Button(false);
      } else if (part == 16u) {
        Expect(content.asset.normal_map == "textures/checker.tga" &&
                   content.asset.albedo_map == "textures/checker.tga",
               "one texture goes to two slots");
      }
      break;
    case 4u: // undo it through the command of the editor
      if (part == 2u) {
        Expect(app->Query<CommandRegistry>()->IsEnabled(*app, "edit.undo"),
               "the panel has the commands of editing");
        Run("edit.undo");
      } else if (part == 8u) {
        Expect(content.asset.normal_map.empty() && !content.asset.albedo_map.empty(),
               "undo takes the link back");
      }
      break;
    case 5u:
      if (part == 2u) {
        Run("scene.save");
        Expect(!document.IsDirty(), "saving with the focus saves the material");
        Expect(app->Query<CommandRegistry>()->IsEnabled(*app, "material.edit"),
               "the selected entity's material can be edited");
        std::printf("%u steps were wrong\n", failed);
      }
      break;
    default:
      break;
    }
  }

  void Report(const VoidResult &result) const {
    if (!result) {
      std::printf("%s\n", result.error().message.c_str());
    }
  }

  [[nodiscard]] ImVec2 NodeAt(u32 node, f32 x, f32 y) const {
    const glm::vec2 place = Document().Places().nodes[node].position;
    const glm::vec2 size = NodeExtent(Document().Asset().nodes[node]);
    return Panel().Canvas().ToScreen(place + size * glm::vec2(x, y));
  }
  void Mouse(ImVec2 to) const {
    test::Script([&] { ImGui::GetIO().AddMousePosEvent(to.x, to.y); });
  }
  void Button(bool down, int button = 0) const {
    test::Script([&] { ImGui::GetIO().AddMouseButtonEvent(button, down); });
  }
  void Key(ImGuiKey key, bool down, bool ctrl = false) const {
    test::Script([&] {
      ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, ctrl && down);
      ImGui::GetIO().AddKeyEvent(key, down);
    });
  }

  // One step in ten frames, so that every event is seen by a frame of its own.
  void Edit() {
    const u32 since = frame < 20u ? 0u : frame - 20u;
    const u32 step = since / 10u;
    const u32 part = since % 10u;
    GraphDocument &document = Document();
    const size_t nodes = document.Asset().nodes.size();
    switch (step) {
    case 0u: // select the blend space
      if (part == 1u) {
        Mouse(NodeAt(1u, 0.5f, 0.15f));
      } else if (part == 3u) {
        Button(true);
      } else if (part == 4u) {
        Button(false);
      } else if (part == 9u) {
        Expect(Panel().Canvas().SelectedNodes() == std::vector<u32>{1u}, "a click selects a node");
      }
      break;
    case 1u: // drag it
      if (part == 1u) {
        at = NodeAt(1u, 0.5f, 0.15f);
        step_before = static_cast<u32>(document.History().Count());
        Button(true);
      } else if (part >= 3u && part <= 6u) {
        Mouse({at.x - 15.0f * static_cast<f32>(part), at.y + 10.0f * static_cast<f32>(part)});
      } else if (part == 7u) {
        Button(false);
      } else if (part == 9u) {
        Expect(document.History().Count() == step_before + 1u &&
                   document.History().UndoLabel() == "Move Nodes",
               "a drag is one step");
      }
      break;
    case 2u: // delete it and take that back, through the commands of the editor
      if (part == 1u) {
        Run("edit.delete");
      } else if (part == 4u) {
        Expect(nodes == 7u, "delete removes the node");
        Run("edit.undo");
      } else if (part == 8u) {
        Expect(nodes == 8u, "undo brings it back");
      }
      break;
    case 3u: // pull a link into the open and add a node there
      if (part == 1u) {
        Mouse(NodeAt(5u, 1.0f, 41.0f / NodeExtent(document.Asset().nodes[5]).y));
      } else if (part == 3u) {
        Button(true);
      } else if (part == 5u) {
        Mouse({at.x + 60.0f, Panel().Canvas().ScreenMax().y - 40.0f});
      } else if (part == 8u) {
        Button(false);
      }
      break;
    case 4u:
      if (part == 1u) {
        test::Script([&] { ImGui::GetIO().AddInputCharactersUTF8("additive"); });
      } else if (part == 4u) {
        Key(ImGuiKey_Enter, true);
      } else if (part == 5u) {
        Key(ImGuiKey_Enter, false);
      } else if (part == 9u) {
        Expect(nodes == 9u && document.Asset().nodes.back().kind == NodeKind::Additive &&
                   InputOf(document.Asset().nodes.back(), 0u) == 5u,
               "a dropped link adds the chosen node and connects it");
        Expect(Panel().Canvas().SelectedNodes() == std::vector<u32>{8u}, "it is selected");
      }
      break;
    case 5u: // copy and paste; the list took the focus from the canvas
      if (part == 1u) {
        Mouse({Panel().Canvas().ScreenMin().x + 8.0f, Panel().Canvas().ScreenMax().y - 8.0f});
      } else if (part == 2u) {
        Button(true);
      } else if (part == 3u) {
        Button(false);
      } else if (part == 5u) {
        Run("edit.select_all");
      } else if (part == 7u) {
        Key(ImGuiKey_C, true, true);
      } else if (part == 8u) {
        Key(ImGuiKey_C, false);
      }
      break;
    case 6u:
      if (part == 1u) {
        Key(ImGuiKey_V, true, true);
      } else if (part == 2u) {
        Key(ImGuiKey_V, false);
      } else if (part == 5u) {
        // Everything but the result.
        Expect(nodes == 17u, "copy and paste");
        Run("edit.undo");
      } else if (part == 8u) {
        Expect(nodes == 9u, "undoing a paste");
        Mouse(NodeAt(4u, 0.6f, 0.1f));
      }
      break;
    case 7u: // open the state machine
      if (part == 1u || part == 3u) {
        Button(true);
      } else if (part == 2u || part == 4u) {
        Button(false);
      } else if (part == 8u) {
        Expect(document.Level() == GraphPath{}.Into(4u), "a double click opens the states");
      }
      break;
    case 8u:
      if (part == 1u) {
        Key(ImGuiKey_Tab, true);
      } else if (part == 2u) {
        Key(ImGuiKey_Tab, false);
      } else if (part == 5u) {
        Key(ImGuiKey_Escape, true);
      } else if (part == 6u) {
        Key(ImGuiKey_Escape, false);
      } else if (part == 9u) {
        Run("scene.save");
        Expect(!document.IsDirty(), "saving with the focus saves the graph");
      }
      break;
    case 9u: // elsewhere the same commands are for the scene again
      if (part == 1u) {
        ImGui::SetWindowFocus(nullptr);
        ImGui::SetWindowFocus("###viewport");
        step_before = static_cast<u32>(document.History().Position());
      } else if (part == 4u) {
        CommandRegistry &commands = *app->Query<CommandRegistry>();
        Expect(!commands.IsEnabled(*app, "edit.undo"),
               "without the focus undo is for the scene, which has nothing to undo");
        std::printf("%u steps were wrong\n", failed);
      }
      break;
    default:
      break;
    }
  }

  void Drive() {
    ++frame;
    if (frame == 3u) {
      test::ShieldInput();
      Run(scene == "tree"                 ? "workspace.world"
          : scene == "hidden"             ? "workspace.compose"
          : scene.starts_with("material") ? "workspace.lookdev"
                                          : "workspace.motion");
    }
    if (scene.starts_with("material")) {
      if (frame == 6u) {
        AddSphere();
      }
      if (scene == "material" && frame == 40u) {
        // The node of the missing file, which is below the others.
        Materials().Canvas().Select({3u});
        Materials().Canvas().Frame();
      }
      if (scene == "material_edit") {
        EditMaterial();
      }
      return;
    }
    if (scene == "edit") {
      Edit();
      return;
    }
    if (scene == "drawer") {
      // The graph slides up from the bottom edge while the pointer rests there.
      if (frame == 10u) {
        Run("panels.compact_bottom");
      }
      if (frame >= 20u) {
        test::Script([] {
          ImGuiIO &io = ImGui::GetIO();
          io.AddMousePosEvent(io.DisplaySize.x * 0.5f,
                              io.DisplaySize.y - 26.0f * ImGui::GetStyle().FontScaleMain);
        });
      }
      return;
    }
    if (scene == "graph" && frame == 40u) {
      Panel().Canvas().Select({1u});
    } else if (scene == "states" && frame == 40u) {
      const ImVec2 a = Panel().Canvas().ToScreen(StatePlace(0u) + glm::vec2(150.0f, 19.0f));
      const ImVec2 b = Panel().Canvas().ToScreen(StatePlace(1u) + glm::vec2(0.0f, 19.0f));
      Mouse({(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f});
    } else if (scene == "states" && (frame == 44u || frame == 45u)) {
      Button(frame == 44u);
    } else if (scene == "problems" && frame == 40u) {
      Mouse(NodeAt(7u, 0.5f, 0.3f));
    } else if (scene == "add" && frame == 40u) {
      const ImVec2 min = Panel().Canvas().ScreenMin();
      const ImVec2 max = Panel().Canvas().ScreenMax();
      Mouse({(min.x + max.x) * 0.5f, min.y + 40.0f});
    } else if (scene == "add" && (frame == 44u || frame == 45u)) {
      Button(frame == 44u, 1);
    } else if (scene == "add" && frame == 52u) {
      test::Script([] { ImGui::GetIO().AddInputCharactersUTF8("bl"); });
    }
  }

  [[nodiscard]] glm::vec2 StatePlace(u32 state) const {
    return Document().Places().nodes[4].states[state];
  }
};

VoidResult Activate(App &app) {
  MOSAIC_TRY_ASSIGN(Check * check, app.EmplaceResource<Check>());
  check->app = &app;
  const char *scene = std::getenv("GRAPHS_CHECK_SCENE");
  check->scene = scene != nullptr ? scene : "graph";
  MOSAIC_TRY(check->Start());
  // Measures the panel by standing in for its entry.
  UiRegistry &registry = *app.Query<UiRegistry>();
  PanelDesc panel = *registry.FindPanel("anim_graph");
  registry.RemovePanel("anim_graph");
  panel.draw = [check, draw = std::move(panel.draw)](UiFrame &frame) {
    const Clock::time_point start = Clock::now();
    draw(frame);
    // The first frames load glyphs.
    if (check->frame > 30u) {
      check->in_panel += Clock::now() - start;
      ++check->panel_frames;
    }
  };
  MOSAIC_TRY(registry.AddPanel(std::move(panel)));
  if (check->scene.starts_with("material")) {
    return registry.AddOverlay(
        {.id = "check", .order = 100, .draw = [check](UiFrame &) { check->Drive(); }});
  }
  registry.RemoveOverlay("anim_graph.update");
  return registry.AddOverlay({.id = "check", .order = 100, .draw = [check](UiFrame &) {
                                const Clock::time_point start = Clock::now();
                                check->Panel().Update();
                                check->in_update += Clock::now() - start;
                                check->Drive();
                              }});
}

VoidResult Deactivate(App &app) {
  const Check &check = *app.Query<Check>();
  const auto ms = [](Clock::duration time) {
    return std::chrono::duration<f64, std::milli>(time).count();
  };
  std::printf("the panel took %.3f ms per frame over %u frames; without it, %.5f ms of %u frames\n",
              check.panel_frames > 0u ? ms(check.in_panel) / check.panel_frames : 0.0,
              check.panel_frames, check.frame > 0u ? ms(check.in_update) / check.frame : 0.0,
              check.frame);
  app.Query<UiRegistry>()->RemoveOverlay("check");
  app.RemoveResource<Check>();
  return {};
}

} // namespace

int main(int argc, char **argv) {
  const std::array modules{EditorCoreModule(),
                           animation::MakeAnimationModuleDesc(),
                           EditorViewportModule(),
                           EditorOutlinerModule(),
                           EditorAssetsModule(),
                           EditorAnimGraphModule(),
                           EditorMaterialModule(),
                           EditorAiDebugModule(),
                           ModuleDesc{.id = "check.graphs",
                                      .version = {0, 1, 0},
                                      .host_api = HostApiRange(),
                                      .deps = {{.id = "editor.viewport"},
                                               {.id = "editor.anim_graph"},
                                               {.id = "editor.material"}},
                                      .activate = &Activate,
                                      .deactivate = &Deactivate}};
  return RunEditor(argc, argv, modules);
}
