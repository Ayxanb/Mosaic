// The model of the graph editors, without a window.
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include <doctest/doctest.h>

#include <mosaic/ai/behavior_tree.hpp>
#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/app/app.hpp>
#include <mosaic/base/path_arg.hpp>

#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_anim_graph/graph_document.hpp"
#include "modules/editor_anim_graph/graph_layout.hpp"
#include "modules/editor_anim_graph/graph_live.hpp"
#include "modules/editor_anim_graph/graph_model.hpp"
#include "modules/editor_material/material_document.hpp"
#include "modules/editor_ai_debug/tree_picture.hpp"

namespace {

namespace fs = std::filesystem;
using namespace mosaic;
using namespace mosaic::editor;
using namespace mosaic::animation;

template <typename T> T Require(Result<T> result) {
  if (!result) {
    FAIL(result.error().message);
  }
  return std::move(*result);
}
void Require(const VoidResult &result) {
  if (!result) {
    FAIL(result.error().message);
  }
}

[[nodiscard]] std::string Utf8(const fs::path &path) { return std::string(PathArg(path).Utf8()); }

[[nodiscard]] fs::path EmptyDir(const std::string &name) {
  const fs::path dir = PathFromUtf8<fs::path>(EDITOR_TEST_TMP) / name;
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  return dir;
}

[[nodiscard]] std::string ReadAll(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

// The engine's own format says whether two graphs are the same.
[[nodiscard]] std::string Text(const AnimGraphAsset &asset) {
  static const fs::path dir = EmptyDir("text");
  Require(SaveGraph(asset, dir / "a.animgraph"));
  return ReadAll(dir / "a.animgraph");
}

struct Project {
  fs::path dir;
  ProjectManager manager;

  explicit Project(const std::string &name) : dir(EmptyDir(name)), manager(Engine()) {
    std::ofstream(dir / "pack.json")
        << R"({"id": "harbor", "version": "1.0.0", "deps": [{"id": "engine"}]})";
    Require(manager.Open(Utf8(dir)));
  }
  static std::string Engine() {
    const fs::path engine = EmptyDir("engine");
    std::ofstream(engine / "pack.json") << R"({"id": "engine", "version": "0.2.0"})";
    return Utf8(engine);
  }
};

constexpr GraphPath kRoot{};

[[nodiscard]] AnimGraphAsset &Root(GraphContent &content) { return content.asset; }

/// Every kind of node, a state machine with a nested graph, variables, masks and layers.
[[nodiscard]] GraphContent MakeRichGraph() {
  GraphContent content = MakeEmptyGraph();
  AnimGraphAsset &graph = Root(content);
  graph.variables = {{"speed", VarType::Float, {1.5f, 0.0f, 0.0f, 0.0f}},
                     {"turn", VarType::Float, {}},
                     {"grounded", VarType::Bool, {1.0f, 0.0f, 0.0f, 0.0f}},
                     {"jump", VarType::Trigger, {}},
                     {"target", VarType::Vec3, {1.0f, 2.0f, 3.0f, 0.0f}}};
  graph.masks = {{"upper", 0.0f, {{"spine", 1.0f, true}, {"head", 0.5f, false}}}};
  std::vector<u32> ids;
  for (const NodeKind kind : AddableKinds()) {
    ids.push_back(AddNode(content, kRoot, kind, {0.0f, 0.0f}));
  }
  const auto id = [&](NodeKind kind) {
    for (const u32 node : ids) {
      if (graph.nodes[node].kind == kind) {
        return node;
      }
    }
    return kNoNode;
  };
  GraphNode &clip = graph.nodes[id(NodeKind::ClipSampler)];
  clip.clip = "Walk";
  clip.speed = 1.25f;
  clip.rate_var = "speed";
  clip.sync_group = "feet";
  clip.root_motion = true;
  GraphNode &line = graph.nodes[id(NodeKind::BlendSpace1D)];
  line.x_var = "speed";
  line.samples_1d = {{"Idle", 0.0f}, {"Walk", 1.0f}, {"Run", 4.0f}};
  GraphNode &plane = graph.nodes[id(NodeKind::BlendSpace2D)];
  plane.x_var = "speed";
  plane.y_var = "turn";
  plane.samples_2d = {{"Idle", 0.0f, 0.0f}, {"Left", 0.0f, -1.0f}};
  GraphNode &layers = graph.nodes[id(NodeKind::LayeredBlend)];
  layers.layers[0] = {"upper", "speed", true};
  GraphNode &fabrik = graph.nodes[id(NodeKind::Fabrik)];
  fabrik.chain_joints = {"a", "b", "c"};
  fabrik.target_var = "target";
  GraphNode &look = graph.nodes[id(NodeKind::LookAt)];
  look.joint_a = "head";
  look.target_var = "target";
  look.look_axis = {1.0f, 0.0f, 0.0f};
  graph.nodes[id(NodeKind::Blend)].weight_var = "speed";
  graph.nodes[id(NodeKind::Additive)].mask = "upper";

  const u32 machine = id(NodeKind::StateMachine);
  const GraphPath states = kRoot.Into(machine);
  (void)AddState(content, states, {0.0f, 0.0f});
  (void)AddState(content, states, {200.0f, 0.0f});
  (void)AddState(content, states, {400.0f, 0.0f});
  const u32 nested = NestGraph(content, states, 1u);
  const GraphPath inside = states.Into(nested);
  const u32 jump = AddNode(content, inside, NodeKind::ClipSampler, {0.0f, 0.0f});
  FindGraph(content.asset, inside)->nodes[jump].clip = "Jump";
  FindGraph(content.asset, inside)->nodes[jump].rate_var = "speed";
  Require(Connect(content, inside, jump, FindGraph(content.asset, inside)->result_node, 0u));
  (void)AddTransition(content, states, 0u, 1u);
  (void)AddTransition(content, states, 1u, 2u);
  (void)AddTransition(content, states, TransitionDesc::kAnyState, 0u);
  GraphNode &sm = *FindMachine(content.asset, states);
  sm.transitions[0].conditions = {{"jump", Compare::TriggerSet, 0.0f},
                                  {"speed", Compare::Greater, 0.5f}};
  sm.transitions[1].exit_time = 0.9f;
  sm.transitions[1].mode = TransitionMode::CrossFade;
  sm.transitions[2].conditions = {{"grounded", Compare::IsTrue, 0.0f}};

  Require(Connect(content, kRoot, id(NodeKind::ClipSampler), machine, 0u));
  Require(Connect(content, kRoot, id(NodeKind::BlendSpace1D), machine, 2u));
  Require(Connect(content, kRoot, machine, id(NodeKind::Blend), 0u));
  Require(Connect(content, kRoot, id(NodeKind::BlendSpace2D), id(NodeKind::Blend), 1u));
  Require(Connect(content, kRoot, id(NodeKind::Blend), id(NodeKind::LayeredBlend), 0u));
  Require(Connect(content, kRoot, id(NodeKind::RefPose), id(NodeKind::LayeredBlend), 1u));
  Require(Connect(content, kRoot, id(NodeKind::LayeredBlend), id(NodeKind::Additive), 0u));
  Require(Connect(content, kRoot, id(NodeKind::RefPose), id(NodeKind::Additive), 1u));
  Require(Connect(content, kRoot, id(NodeKind::Additive), id(NodeKind::TwoBoneIK), 0u));
  Require(Connect(content, kRoot, id(NodeKind::TwoBoneIK), id(NodeKind::Fabrik), 0u));
  Require(Connect(content, kRoot, id(NodeKind::Fabrik), id(NodeKind::FootIK), 0u));
  Require(Connect(content, kRoot, id(NodeKind::FootIK), id(NodeKind::LookAt), 0u));
  Require(Connect(content, kRoot, id(NodeKind::LookAt), graph.result_node, 0u));
  return content;
}

[[nodiscard]] u32 Find(const AnimGraphAsset &graph, NodeKind kind) {
  for (u32 id = 0u; id < graph.nodes.size(); ++id) {
    if (graph.nodes[id].kind == kind) {
      return id;
    }
  }
  return kNoNode;
}

// Every index is one, and the places are parallel to the asset.
void CheckConsistent(const AnimGraphAsset &graph, const GraphPlaces &places) {
  REQUIRE(places.nodes.size() == graph.nodes.size());
  REQUIRE(places.sub_graphs.size() == graph.sub_graphs.size());
  REQUIRE(graph.result_node < graph.nodes.size());
  CHECK(graph.nodes[graph.result_node].kind == NodeKind::Result);
  for (u32 id = 0u; id < graph.nodes.size(); ++id) {
    const GraphNode &node = graph.nodes[id];
    CHECK((node.inputs.empty() || node.inputs.back() != kNoNode));
    for (const u32 input : node.inputs) {
      CHECK((input == kNoNode || input < graph.nodes.size()));
    }
    CHECK(places.nodes[id].states.size() == node.states.size());
    CHECK((node.states.empty() || node.default_state < node.states.size()));
    for (const StateDesc &state : node.states) {
      CHECK((state.sub_graph_index == U32_MAX || state.sub_graph_index < graph.sub_graphs.size()));
    }
    for (const TransitionDesc &transition : node.transitions) {
      CHECK(transition.to < node.states.size());
      CHECK((transition.from == TransitionDesc::kAnyState || transition.from < node.states.size()));
    }
  }
  for (size_t i = 0u; i < graph.sub_graphs.size(); ++i) {
    CheckConsistent(graph.sub_graphs[i], places.sub_graphs[i]);
  }
}

TEST_CASE("a graph of every kind survives saving, and its places too") {
  Project project("round_trip");
  GraphDocument document;
  Require(document.Create(project.manager, "animations/hero.animgraph"));
  CHECK_FALSE(document.IsDirty());
  const GraphContent rich = MakeRichGraph();
  Require(document.Edit("Fill", [&](GraphContent &content) -> VoidResult {
    content = rich;
    content.places.nodes[3].position = {123.0f, -45.0f};
    content.places.sub_graphs[0].nodes[1].position = {7.0f, 9.0f};
    return {};
  }));
  CHECK(document.IsDirty());
  const GraphPlaces places = document.Places();
  Require(document.Save(project.manager));
  CHECK_FALSE(document.IsDirty());
  // The graph alone, without a temporary file beside it.
  CHECK(std::distance(fs::directory_iterator(project.dir / "animations"), {}) == 1);
  CHECK(fs::exists(project.dir / ".editor/graphs/animations/hero.animgraph.json"));

  // A recovery copy brings back the graph and its places as an unsaved step.
  const std::string copy = Utf8(project.dir / "graph.copy");
  document.Move("Move", [](GraphPlaces &all) { all.nodes[2].position = {40.0f, 50.0f}; });
  Require(document.WriteCopy(copy));
  GraphDocument restored;
  Require(restored.RestoreCopy(project.manager, copy, "animations/hero.animgraph"));
  CHECK(Text(restored.Asset()) == Text(rich.asset));
  CHECK(restored.Places() == document.Places());
  CHECK(restored.IsDirty());
  fs::remove(project.dir / "graph.copy");
  fs::remove(project.dir / "graph.copy.places");

  GraphDocument again;
  Require(again.Open(project.manager, "animations/hero.animgraph"));
  CHECK(Text(again.Asset()) == Text(rich.asset));
  CHECK(again.Places() == places);
  Require(again.Save(project.manager));
  CHECK(ReadAll(project.dir / "animations/hero.animgraph") == Text(rich.asset));

  // The places are not the project's content.
  for (const std::string &file : Require(project.manager.Files())) {
    CHECK(file.find(".editor") == std::string::npos);
  }
  CHECK_FALSE(document.Create(project.manager, "animations/hero.animgraph"));
  CHECK_FALSE(document.Create(project.manager, "../outside.animgraph"));
  CHECK_FALSE(document.Create(project.manager, "animations/hero.json"));
  CHECK_FALSE(document.Create(project.manager, ".animgraph"));
}

TEST_CASE("a failed save keeps the old file") {
  Project project("failed_save");
  GraphDocument document;
  Require(document.Create(project.manager, "hero.animgraph"));
  const std::string before = ReadAll(project.dir / "hero.animgraph");
  Require(document.Edit("Add", [](GraphContent &content) -> VoidResult {
    (void)AddNode(content, {}, NodeKind::RefPose, {});
    return {};
  }));
  // Windows does not replace a read-only file, and other systems make none in such a directory.
  const fs::perms write = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
  fs::permissions(project.dir / "hero.animgraph", write, fs::perm_options::remove);
  fs::permissions(project.dir, write, fs::perm_options::remove);
  CHECK_FALSE(document.Save(project.manager));
  CHECK(document.IsDirty());
  CHECK(ReadAll(project.dir / "hero.animgraph") == before);
  fs::permissions(project.dir, fs::perms::owner_write, fs::perm_options::add);
  fs::permissions(project.dir / "hero.animgraph", fs::perms::owner_write, fs::perm_options::add);
  Require(document.Save(project.manager));
  CHECK(ReadAll(project.dir / "hero.animgraph") != before);
}

TEST_CASE("a graph that another program changed is replaced only when asked twice") {
  Project project("outside_change");
  const fs::path file = project.dir / "hero.animgraph";
  GraphDocument document;
  Require(document.Create(project.manager, "hero.animgraph"));
  CHECK_FALSE(document.IsOutdated(project.manager));
  const std::string mine = ReadAll(file);
  const auto add = [&] {
    Require(document.Edit("Add", [](GraphContent &content) -> VoidResult {
      (void)AddNode(content, {}, NodeKind::RefPose, {});
      return {};
    }));
  };
  add();
  const std::string theirs = mine + "\n";
  std::ofstream(file, std::ios::binary) << theirs;
  CHECK(document.IsOutdated(project.manager));
  CHECK_FALSE(document.Save(project.manager));
  CHECK(document.IsDirty());
  CHECK(ReadAll(file) == theirs);
  // A change after the warning is another one.
  std::ofstream(file, std::ios::binary) << theirs << "\n";
  CHECK_FALSE(document.Save(project.manager));
  Require(document.Save(project.manager));
  CHECK(ReadAll(file) != theirs);
  CHECK_FALSE(document.IsOutdated(project.manager));
  add();
  Require(document.Save(project.manager));
}

TEST_CASE("undo and redo of every kind of edit give the exact graph") {
  Project project("undo");
  GraphDocument document;
  Require(document.Create(project.manager, "hero.animgraph"));
  const GraphContent rich = MakeRichGraph();
  Require(document.Edit("Fill", [&](GraphContent &content) -> VoidResult {
    content = rich;
    return {};
  }));
  const u32 machine = Find(rich.asset, NodeKind::StateMachine);
  const u32 blend = Find(rich.asset, NodeKind::Blend);
  const u32 layers = Find(rich.asset, NodeKind::LayeredBlend);
  const GraphPath states = GraphPath{}.Into(machine);
  using Change = std::function<VoidResult(GraphContent &)>;
  const auto plain = [](auto change) -> Change {
    return [change](GraphContent &content) -> VoidResult {
      change(content);
      return {};
    };
  };
  const std::vector<std::pair<GraphPath, Change>> edits = {
      {{}, plain([](GraphContent &c) { (void)AddNode(c, {}, NodeKind::LayeredBlend, {1, 2}); })},
      {{}, plain([=](GraphContent &c) { RemoveNodes(c, {}, std::vector{blend}); })},
      {{}, plain([=](GraphContent &c) { RemoveNodes(c, {}, std::vector{machine}); })},
      {{}, [=](GraphContent &c) { return Connect(c, {}, machine, layers, 1u); }},
      {{}, plain([=](GraphContent &c) { Disconnect(c, {}, blend, 0u); })},
      {{}, plain([=](GraphContent &c) { AddLayer(c, {}, layers); })},
      {{}, plain([=](GraphContent &c) { RemoveLayer(c, {}, layers, 0u); })},
      {{}, plain([=](GraphContent &c) { c.asset.nodes[blend].name = "Mix"; })},
      {{}, [](GraphContent &c) { return RenameVariable(c.asset, 0u, "velocity"); }},
      {{}, [](GraphContent &c) { return RenameMask(c.asset, 0u, "torso"); }},
      {states, plain([=](GraphContent &c) { (void)AddState(c, states, {5, 5}); })},
      {states, plain([=](GraphContent &c) { RemoveStates(c, states, std::vector{0u}); })},
      {states, plain([=](GraphContent &c) { RemoveStates(c, states, std::vector{1u, 2u}); })},
      {states, plain([=](GraphContent &c) { (void)AddTransition(c, states, 2u, 0u); })},
      {states, plain([=](GraphContent &c) { RemoveTransitions(c, states, std::vector{1u}); })},
      {states, plain([=](GraphContent &c) { (void)NestGraph(c, states, 0u); })},
      {states, plain([=](GraphContent &c) {
         (void)Paste(c, states, Copy(c, states, std::vector{0u, 1u}), {9, 9});
       })},
  };
  for (const auto &[level, change] : edits) {
    document.SetLevel(level);
    const std::string before = Text(document.Asset());
    const GraphPlaces places_before = document.Places();
    Require(document.Edit("Edit", change));
    CheckConsistent(document.Asset(), document.Places());
    const std::string after = Text(document.Asset());
    const GraphPlaces places_after = document.Places();
    CHECK((after != before || places_after != places_before));
    document.SetLevel({});
    Require(document.History().Undo());
    CHECK(Text(document.Asset()) == before);
    CHECK(document.Places() == places_before);
    CHECK(document.Level() == level); // the user sees what is undone
    Require(document.History().Redo());
    CHECK(Text(document.Asset()) == after);
    CHECK(document.Places() == places_after);
    Require(document.History().Undo());
  }
  document.Move("Move", [](GraphPlaces &places) { places.nodes[0].position = {1.0f, 1.0f}; });
  CHECK(document.Places().nodes[0].position == glm::vec2(1.0f, 1.0f));
  Require(document.History().Undo());
  CHECK(document.Places() == rich.places);
}

TEST_CASE("edits of one key merge until they are sealed, and closing ends the history") {
  Project project("merge");
  GraphDocument document;
  Require(document.Create(project.manager, "hero.animgraph"));
  const auto speed = [&](f32 value) {
    Require(document.Edit(
        "Change Speed",
        [value](GraphContent &content) -> VoidResult {
          content.asset.nodes[0].speed = value;
          return {};
        },
        7u));
  };
  speed(2.0f);
  speed(3.0f);
  CHECK(document.History().Count() == 1u);
  document.History().Seal();
  speed(4.0f);
  CHECK(document.History().Count() == 2u);
  Require(document.History().Undo());
  CHECK(document.Asset().nodes[0].speed == 3.0f);
  Require(document.History().Undo());
  CHECK(document.Asset().nodes[0].speed == 1.0f);
  CHECK_FALSE(document.IsDirty());

  // An edit that fails leaves nothing behind.
  const u64 revision = document.AssetRevision();
  CHECK_FALSE(document.Edit("Fail", [](GraphContent &content) -> VoidResult {
    content.asset.nodes.clear();
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "no"});
  }));
  CHECK(document.AssetRevision() == revision);
  CHECK(document.Asset().nodes.size() == 1u);

  document.Close();
  CHECK_FALSE(document.IsOpen());
  CHECK_FALSE(document.History().CanUndo());
  CHECK_FALSE(document.History().CanRedo());
  CHECK_FALSE(document.History().Undo());
  CHECK_FALSE(document.Edit("Late", [](GraphContent &) -> VoidResult { return {}; }));
}

TEST_CASE("removing nodes keeps every index right") {
  const GraphContent rich = MakeRichGraph();
  // Each node alone, then ever more of them.
  for (u32 id = 0u; id < rich.asset.nodes.size(); ++id) {
    GraphContent content = rich;
    std::vector<std::string> names;
    for (u32 other = 0u; other < content.asset.nodes.size(); ++other) {
      content.asset.nodes[other].name = "n" + std::to_string(other);
    }
    const GraphContent named = content;
    RemoveNodes(content, {}, std::vector{id});
    CheckConsistent(content.asset, content.places);
    const bool result = id == rich.asset.result_node;
    CHECK(content.asset.nodes.size() == rich.asset.nodes.size() - (result ? 0u : 1u));
    // Whoever is left still has the inputs it had, by name.
    for (const GraphNode &node : content.asset.nodes) {
      const GraphNode &was = named.asset.nodes[static_cast<size_t>(std::stoi(node.name.substr(1)))];
      for (u32 slot = 0u; slot < was.inputs.size(); ++slot) {
        const u32 now = InputOf(node, slot);
        const u32 then = was.inputs[slot];
        if (then == kNoNode || (then == id && !result)) {
          CHECK(now == kNoNode);
        } else {
          REQUIRE(now != kNoNode);
          CHECK(content.asset.nodes[now].name == named.asset.nodes[then].name);
        }
      }
    }
  }
  GraphContent content = rich;
  const u32 machine = Find(content.asset, NodeKind::StateMachine);
  CHECK(content.asset.sub_graphs.size() == 1u);
  RemoveNodes(content, {}, std::vector{machine});
  CHECK(content.asset.sub_graphs.empty());
  CHECK(content.places.sub_graphs.empty());
}

TEST_CASE("removing states keeps their inputs, transitions and the default state") {
  GraphContent content = MakeRichGraph();
  const u32 machine = Find(content.asset, NodeKind::StateMachine);
  const GraphPath states = GraphPath{}.Into(machine);
  GraphNode &node = content.asset.nodes[machine];
  node.default_state = 2u;
  node.states[0].name = "Idle";
  node.states[2].name = "Land";
  const u32 land_pose = node.inputs[2];
  RemoveStates(content, states, std::vector{0u});
  const GraphNode &after = content.asset.nodes[machine];
  REQUIRE(after.states.size() == 2u);
  CHECK(after.states[1].name == "Land");
  CHECK(after.default_state == 1u);
  CHECK(InputOf(after, 0u) == kNoNode); // has a graph of its own
  CHECK(InputOf(after, 1u) == land_pose);
  REQUIRE(after.transitions.size() == 1u);
  CHECK(after.transitions[0].from == 0u);
  CHECK(after.transitions[0].to == 1u);
  CHECK(content.asset.sub_graphs.size() == 1u);
  RemoveStates(content, states, std::vector{0u});
  CHECK(content.asset.sub_graphs.empty());
  CheckConsistent(content.asset, content.places);
}

TEST_CASE("connections: cycles, wrong ends and holes") {
  GraphContent content = MakeEmptyGraph();
  const u32 a = AddNode(content, {}, NodeKind::Blend, {});
  const u32 b = AddNode(content, {}, NodeKind::Blend, {});
  const u32 clip = AddNode(content, {}, NodeKind::ClipSampler, {});
  Require(Connect(content, {}, a, b, 1u));
  CHECK(content.asset.nodes[b].inputs == std::vector<u32>{kNoNode, a});
  CHECK_FALSE(Connect(content, {}, b, a, 0u));
  CHECK_FALSE(Connect(content, {}, a, a, 0u));
  CHECK_FALSE(Connect(content, {}, content.asset.result_node, a, 0u));
  CHECK_FALSE(Connect(content, {}, a, clip, 0u));
  CHECK_FALSE(Connect(content, {}, clip, a, 2u));
  Disconnect(content, {}, b, 1u);
  CHECK(content.asset.nodes[b].inputs.empty());
}

TEST_CASE("copies go between levels with what they need") {
  GraphContent content = MakeRichGraph();
  AnimGraphAsset &graph = content.asset;
  const u32 machine = Find(graph, NodeKind::StateMachine);
  const u32 clip_node = Find(graph, NodeKind::ClipSampler);
  const GraphPath inside = GraphPath{}.Into(machine).Into(0u);

  // Into the nested graph: the machine with its own nested graph, and the clip it uses.
  const GraphClip nodes = Copy(content, {}, std::vector{machine, clip_node, graph.result_node});
  CHECK(nodes.content.asset.nodes.size() == 2u);
  const std::vector<u32> added = Paste(content, inside, nodes, {10.0f, 20.0f});
  REQUIRE(added.size() == 2u);
  CheckConsistent(content.asset, content.places);
  const AnimGraphAsset &nested = *FindGraph(content.asset, inside);
  CHECK(nested.nodes.size() == 4u);
  CHECK(nested.sub_graphs.size() == 1u);
  CHECK(nested.variables.size() >= 2u); // speed and what the transitions ask for
  const u32 copy = nested.nodes[added[0]].kind == NodeKind::StateMachine ? added[0] : added[1];
  const u32 copied_clip = copy == added[0] ? added[1] : added[0];
  CHECK(InputOf(nested.nodes[copy], 0u) == copied_clip);
  CHECK(InputOf(nested.nodes[copy], 2u) == kNoNode); // the blend space was not copied
  REQUIRE(Compile(content.asset).has_value());

  // States take the transitions between them along and get names of their own.
  const GraphPath states = GraphPath{}.Into(machine);
  const GraphClip picked = Copy(content, states, std::vector{0u, 1u});
  CHECK(picked.is_states);
  CHECK(Paste(content, {}, picked, {}).empty());
  const std::vector<u32> new_states = Paste(content, states, picked, {});
  CHECK(new_states == std::vector<u32>{3u, 4u});
  const GraphNode &node = content.asset.nodes[machine];
  CHECK(node.states[3].name != node.states[0].name);
  CHECK(node.transitions.size() == 4u);
  CHECK(node.transitions[3].from == 3u);
  CHECK(node.transitions[3].to == 4u);
  CHECK(content.asset.sub_graphs.size() == 2u);
  CheckConsistent(content.asset, content.places);
}

TEST_CASE("renaming follows every reference") {
  GraphContent content = MakeRichGraph();
  Require(RenameVariable(content.asset, 0u, "velocity"));
  const std::string text = Text(content.asset);
  CHECK(text.find("\"speed\"") != std::string::npos); // the field of that name
  CHECK(text.find(": \"speed\"") == std::string::npos);
  CHECK(content.asset.sub_graphs[0].nodes[1].rate_var == "velocity");
  CHECK_FALSE(RenameVariable(content.asset, 0u, "turn"));
  CHECK_FALSE(RenameVariable(content.asset, 0u, ""));
  Require(RenameMask(content.asset, 0u, "torso"));
  CHECK(content.asset.nodes[Find(content.asset, NodeKind::Additive)].mask == "torso");
  CHECK(content.asset.nodes[Find(content.asset, NodeKind::LayeredBlend)].layers[0].mask == "torso");
  CHECK(FreeName(content.asset.variables, "turn") == "turn2");
}

TEST_CASE("problems have a level and no false ones for nested graphs") {
  GraphContent content = MakeRichGraph();
  const u32 machine = Find(content.asset, NodeKind::StateMachine);
  for (const GraphProblem &problem : FindProblems(content.asset)) {
    CHECK_MESSAGE(problem.severity == IssueSeverity::Warning, problem.message);
    CHECK_MESSAGE(problem.message.find("missing") == std::string::npos, problem.message);
    CHECK_MESSAGE(problem.message.find("undeclared") == std::string::npos, problem.message);
    CHECK_MESSAGE(!problem.message.starts_with("node "), problem.message);
  }
  const GraphPath inside = GraphPath{}.Into(machine).Into(0u);
  FindGraph(content.asset, inside)->nodes[1].clip.clear();
  bool found = false;
  for (const GraphProblem &problem : FindProblems(content.asset)) {
    found = found || (problem.level == inside && problem.node == 1u);
  }
  CHECK(found);
  Disconnect(content, {}, Find(content.asset, NodeKind::Blend), 0u);
  found = false;
  for (const GraphProblem &problem : FindProblems(content.asset)) {
    found = found || (problem.severity == IssueSeverity::Error &&
                      problem.node == Find(content.asset, NodeKind::Blend));
  }
  CHECK(found);
  CHECK(FindProblems({}).size() == 1u);
}

void CheckNoOverlap(const AnimGraphAsset &graph, const GraphPlaces &places) {
  const auto apart = [](glm::vec2 a, glm::vec2 a_size, glm::vec2 b, glm::vec2 b_size) {
    return a.x + a_size.x <= b.x || b.x + b_size.x <= a.x || a.y + a_size.y <= b.y ||
           b.y + b_size.y <= a.y;
  };
  const glm::vec2 state_size(NodeMetrics::kStateWidth, NodeMetrics::kStateHeight);
  for (size_t i = 0u; i < graph.nodes.size(); ++i) {
    for (size_t j = i + 1u; j < graph.nodes.size(); ++j) {
      CHECK(apart(places.nodes[i].position, NodeExtent(graph.nodes[i]), places.nodes[j].position,
                  NodeExtent(graph.nodes[j])));
    }
    std::vector<glm::vec2> states = places.nodes[i].states;
    if (!states.empty()) {
      states.push_back(places.nodes[i].any_state);
    }
    for (size_t a = 0u; a < states.size(); ++a) {
      for (size_t b = a + 1u; b < states.size(); ++b) {
        CHECK(apart(states[a], state_size, states[b], state_size));
      }
    }
    for (const u32 input : graph.nodes[i].inputs) {
      if (input < graph.nodes.size()) {
        CHECK(places.nodes[input].position.x < places.nodes[i].position.x);
      }
    }
  }
  for (size_t i = 0u; i < graph.sub_graphs.size(); ++i) {
    CheckNoOverlap(graph.sub_graphs[i], places.sub_graphs[i]);
  }
}

TEST_CASE("the arrangement goes from left to right without overlap") {
  CheckNoOverlap(MakeRichGraph().asset, ArrangeGraph(MakeRichGraph().asset));
  // Two hundred nodes, each fed by earlier ones, and some by nobody.
  GraphContent big = MakeEmptyGraph();
  u32 previous = kNoNode;
  for (u32 i = 0u; i < 199u; ++i) {
    const u32 id = AddNode(big, {}, i % 3u == 0u ? NodeKind::ClipSampler : NodeKind::Blend, {});
    if (previous != kNoNode && i % 3u != 0u) {
      Require(Connect(big, {}, previous, id, i % 2u));
      Require(Connect(big, {}, 1u + (i * 7u) % id == id ? 1u : 1u + (i * 7u) % (id - 1u), id,
                      (i + 1u) % 2u));
    }
    previous = id;
  }
  CheckNoOverlap(big.asset, ArrangeGraph(big.asset));
}

TEST_CASE("a graph with very many nodes and states is arranged at once") {
  constexpr u32 kCount = 100'000u;
  AnimGraphAsset graph;
  graph.nodes.resize(kCount);
  for (u32 id = 1u; id < kCount; ++id) {
    graph.nodes[id].kind = NodeKind::Blend;
    graph.nodes[id].inputs = {id - 1u};
  }
  graph.result_node = kCount - 1u;
  GraphNode &machine = graph.nodes[0];
  machine.kind = NodeKind::StateMachine;
  machine.states.resize(kCount);
  for (u32 state = 1u; state < kCount; ++state) {
    machine.transitions.push_back({.from = state - 1u, .to = state});
  }
  const GraphPlaces places = ArrangeGraph(graph);
  CHECK(places.nodes[0].position.x < places.nodes[1].position.x);
  CHECK(places.nodes[kCount - 2u].position.x < places.nodes[kCount - 1u].position.x);
  CHECK(places.nodes[0].states[1].x < places.nodes[0].states[kCount - 1u].x);

  graph.nodes[0].inputs = {kCount - 1u}; // a cycle, which only a file can hold
  CHECK(ArrangeGraph(graph).nodes.size() == kCount);
}

TEST_CASE("a file places a limited number of texture nodes") {
  std::string text = R"({"schema_version": 1, "textures": [)";
  for (u32 i = 0u; i < 50'000u; ++i) {
    text += (i > 0u ? "," : "") + std::string(R"({"path": ")") + std::to_string(i) +
            R"(.png", "position": [1, 2]})";
  }
  MaterialContent content;
  content.asset.albedo_map = "albedo.png";
  Require(ReadMaterialPlaces(Require(JsonValue::Parse(text + "]}")).View(), content));
  REQUIRE(content.textures.size() == 1025u);
  CHECK(content.textures.back().path == "albedo.png");
}

TEST_CASE("places that no longer fit are arranged anew") {
  GraphContent content = MakeRichGraph();
  content.places = ArrangeGraph(content.asset);
  content.places.nodes[2].position = {-500.0f, 40.0f};
  const JsonValue document = WritePlaces(content.places);
  CHECK(Require(ReadPlaces(document.View(), content.asset)) == content.places);
  AnimGraphAsset other = content.asset;
  other.nodes.push_back({});
  const GraphPlaces read = Require(ReadPlaces(document.View(), other));
  CHECK(read.nodes == ArrangeGraph(other).nodes);
  CHECK(read.sub_graphs == content.places.sub_graphs);
  CHECK_FALSE(ReadPlaces(Require(JsonValue::Parse("{}")).View(), content.asset));
  CHECK_FALSE(
      ReadPlaces(Require(JsonValue::Parse(R"({"schema_version": 2})")).View(), content.asset));
}

TEST_CASE("running nodes are found in the edited graph") {
  GraphContent content = MakeRichGraph();
  for (u32 id = 0u; id < content.asset.nodes.size(); ++id) {
    content.asset.nodes[id].name = "root " + std::to_string(id);
  }
  for (u32 id = 0u; id < content.asset.sub_graphs[0].nodes.size(); ++id) {
    content.asset.sub_graphs[0].nodes[id].name = "nested " + std::to_string(id);
  }
  const u32 machine = Find(content.asset, NodeKind::StateMachine);
  // Two states with the same nested graph are two copies of it.
  content.asset.nodes[machine].states[2].sub_graph_index = 0u;
  const AnimGraphDef definition = Require(Compile(content.asset));
  const CompiledNodes nodes(content.asset);
  REQUIRE(nodes.Match(content.asset, definition));
  REQUIRE(nodes.Sources().size() == definition.nodes.size());
  for (size_t i = 0u; i < definition.nodes.size(); ++i) {
    const CompiledNodes::Source &source = nodes.Sources()[i];
    CHECK(FindGraph(content.asset, source.level)->nodes[source.node].name ==
          definition.nodes[i].name);
  }

  AnimGraphContext context;
  assets::SkeletonAsset skeleton;
  Evaluate(definition, context, skeleton, {}, 0.0f);
  context.SetBool("grounded", false);
  context.SetFloat("speed", 2.0f);
  context.SetTrigger("jump");
  Evaluate(definition, context, skeleton, {}, 0.05f);
  const GraphPath states = GraphPath{}.Into(machine);
  const LiveLevel live = ReadLive(nodes, content.asset, states, context);
  CHECK(live.state == 1u);
  CHECK(live.previous == 0u);
  CHECK(live.transition == 0u);
  CHECK(live.progress > 0.0f);
  const LiveLevel root = ReadLive(nodes, content.asset, {}, context);
  CHECK(root.active[content.asset.result_node] == 1u);
  CHECK(root.active[machine] == 1u);
  const LiveLevel nested = ReadLive(nodes, content.asset, states.Into(0u), context);
  CHECK(nested.active[1] == 1u);

  // An edit since then makes them different graphs.
  content.asset.nodes[machine].states.emplace_back("New");
  CHECK_FALSE(CompiledNodes(content.asset).Match(content.asset, definition));
}

TEST_CASE("a behavior tree: its picture, what runs in it, and its keys") {
  bool alarmed = false;
  ai::BehaviorTreeBuilder builder;
  const auto running = [](ai::BtContext &) { return ai::BtStatus::Running; };
  builder.Selector()
      .Sequence()
      .Condition([&](ai::BtContext &) { return alarmed; })
      .Action(running)
      .End()
      .Inverter()
      .Parallel()
      .Action(running)
      .Sequence()
      .Action(running)
      .End()
      .End()
      .End()
      .End();
  const ai::BehaviorTree tree = builder.Build();
  const TreePicture picture = ArrangeTree(tree);
  REQUIRE(picture.items.size() == tree.nodes.size());
  for (size_t i = 0u; i < picture.items.size(); ++i) {
    const TreePicture::Item &item = picture.items[i];
    CHECK(item.position.x >= 0.0f);
    CHECK(item.position.x + TreePicture::kNode.x <= picture.size.x);
    CHECK(item.position.y + TreePicture::kNode.y <= picture.size.y);
    if (item.parent != U32_MAX) {
      CHECK(item.parent < i);
      CHECK(picture.items[item.parent].position.y < item.position.y);
    }
    for (size_t j = i + 1u; j < picture.items.size(); ++j) {
      const glm::vec2 apart = glm::abs(item.position - picture.items[j].position);
      CHECK((apart.x >= TreePicture::kNode.x || apart.y >= TreePicture::kNode.y));
    }
  }

  ai::Blackboard blackboard;
  ai::BtContext context{.blackboard = &blackboard};
  const auto kinds = [&] {
    std::vector<ai::BtNodeKind> kinds_running;
    const std::vector<u8> marks = RunningNodes(tree, blackboard);
    for (size_t i = 0u; i < marks.size(); ++i) {
      if (marks[i] != 0u) {
        kinds_running.push_back(tree.nodes[i].kind);
      }
    }
    return kinds_running;
  };
  using enum ai::BtNodeKind;
  CHECK(kinds().empty());
  CHECK(tree.Tick(context) == ai::BtStatus::Running);
  CHECK(kinds() == std::vector{Selector, Inverter, Parallel, Action, Sequence, Action});
  alarmed = true;
  CHECK(tree.Tick(context) == ai::BtStatus::Running);
  CHECK(kinds() == std::vector{Selector, Sequence, Action});
  tree.Abort(context);
  CHECK(kinds().empty());
  CHECK(RunningNodes({}, blackboard).empty());
  CHECK(ArrangeTree({}).items.empty());

  CHECK(BlackboardText(2.5f) == "2.5");
  CHECK(BlackboardText(i32{3}) == "3");
  CHECK(BlackboardText(u64{1u} << 40u) == "1099511627776");
  CHECK(BlackboardText(true) == "true");
  CHECK(BlackboardText(glm::vec3(1.0f, 2.0f, 3.0f)) == "1.00, 2.00, 3.00");
  CHECK(BlackboardText(ecs::Entity{7u, 1u}) == "entity 7");
  CHECK(BlackboardText(ecs::Entity{}) == "no entity");
  CHECK(BlackboardText(static_cast<void *>(&alarmed)) == "a pointer");
}

TEST_CASE("the panel with the focus takes over commands") {
  App app = Require(App::Create({.worker_threads = 1u}));
  CommandRegistry commands;
  std::string ran;
  Require(commands.Add({.id = "edit.undo", .title = "Undo", .run = [&](App &) -> VoidResult {
                          ran = "scene";
                          return {};
                        }}));
  bool can = true;
  const std::vector<FocusedCommand> focused{{.id = "edit.undo",
                                             .enabled = [&](App &) { return can; },
                                             .run = [&](App &) -> VoidResult {
                                               ran = "graph";
                                               return {};
                                             }}};
  Require(commands.Run(app, "edit.undo"));
  CHECK(ran == "scene");
  commands.SetFocused(&focused, focused);
  Require(commands.Run(app, "edit.undo"));
  CHECK(ran == "graph");
  can = false;
  CHECK_FALSE(commands.IsEnabled(app, "edit.undo"));
  CHECK_FALSE(commands.Run(app, "edit.undo"));
  commands.ClearFocused(&focused);
  Require(commands.Run(app, "edit.undo"));
  CHECK(ran == "scene");
}

} // namespace

TEST_CASE("material links: one texture in two slots, unlinking and removing its node") {
  MaterialContent content;
  const u32 wood = AddTexture(content, "textures/wood.png", {-280.0f, 0.0f});
  CHECK(AddTexture(content, "textures/wood.png", {0.0f, 0.0f}) == wood);
  Require(LinkTexture(content, wood, 0u));
  Require(LinkTexture(content, wood, 3u));
  CHECK(content.asset.albedo_map == "textures/wood.png");
  CHECK(content.asset.emissive_map == "textures/wood.png");
  CHECK_FALSE(LinkTexture(content, wood + 1u, 0u).has_value());
  CHECK_FALSE(LinkTexture(content, wood, 5u).has_value());
  UnlinkSlot(content, 0u);
  CHECK(content.asset.albedo_map.empty());
  CHECK(content.textures.size() == 1u);
  Require(LinkTexture(content, wood, 0u));
  RemoveTexture(content, wood);
  CHECK(content.textures.empty());
  CHECK(content.asset.albedo_map.empty());
  CHECK(content.asset.emissive_map.empty());
}

TEST_CASE("a material: undo, redo, unsaved changes, saving and loading") {
  Project project("material");
  const std::string path = "materials/crate.mat.json";
  MaterialDocument document;
  CHECK_FALSE(document.Create(project.manager, "materials/crate.json").has_value());
  CHECK_FALSE(document.Create(project.manager, "../crate.mat.json").has_value());
  Require(document.Create(project.manager, path));
  CHECK_FALSE(document.IsDirty());
  CHECK_FALSE(document.Create(project.manager, path).has_value());
  const MaterialContent start = document.Content();

  // A step that changes nothing is not one.
  Require(document.Edit("Nothing", [](MaterialContent &) -> VoidResult { return {}; }));
  CHECK_FALSE(document.IsDirty());

  Require(document.Edit("Link", [](MaterialContent &content) {
    return LinkTexture(content, AddTexture(content, "textures/gone.png", {-280.0f, 0.0f}), 1u);
  }));
  Require(document.Edit("Loose", [](MaterialContent &content) -> VoidResult {
    AddTexture(content, "textures/loose.png", {-280.0f, 150.0f});
    return {};
  }));
  for (const f32 value : {0.25f, 0.75f}) {
    Require(document.Edit(
        "Metallic",
        [value](MaterialContent &content) -> VoidResult {
          content.asset.metallic = value;
          return {};
        },
        7u));
  }
  const MaterialContent edited = document.Content();
  CHECK(document.IsDirty());
  CHECK(document.History().Count() == 3u);
  for (u32 i = 0u; i < 3u; ++i) {
    Require(document.History().Undo());
  }
  CHECK(document.Content() == start);
  CHECK_FALSE(document.IsDirty());
  for (u32 i = 0u; i < 3u; ++i) {
    Require(document.History().Redo());
  }
  CHECK(document.Content() == edited);

  Require(document.Save(project.manager));
  CHECK_FALSE(document.IsDirty());
  // The loose node is kept with the places only.
  const fs::path file = PathFromUtf8<fs::path>(project.manager.DiskPath(path));
  CHECK(ReadAll(file).find("loose") == std::string::npos);
  MaterialDocument loaded;
  Require(loaded.Open(project.manager, path));
  CHECK(loaded.Content() == edited);

  SUBCASE("what a mod patches does not get into the file") {
    fs::create_directories(project.dir / "mods/rust/materials");
    std::ofstream(project.dir / "mods/rust/pack.json")
        << R"({"id": "rust", "version": "1.0.0", "deps": [{"id": "harbor"}]})";
    std::ofstream(project.dir / "mods/rust" / path) << R"({"roughness": 0.875})";
    Require(project.manager.Open(Utf8(project.dir)));
    Require(loaded.Open(project.manager, path));
    CHECK(loaded.Content().asset.roughness == 0.875f);
    Require(loaded.Edit("Metallic", [](MaterialContent &content) -> VoidResult {
      content.asset.metallic = 0.25f;
      return {};
    }));
    Require(loaded.Save(project.manager));
    const JsonValue saved = Require(JsonValue::Parse(ReadAll(file)));
    const auto own = Require(gfx_3d::ReadMaterialAsset(saved.View(), path));
    CHECK(own.metallic == 0.25f);
    CHECK(own.roughness == edited.asset.roughness);
  }
  SUBCASE("a recovery copy becomes the unsaved state again") {
    Require(document.Edit("Loose", [](MaterialContent &content) -> VoidResult {
      AddTexture(content, "textures/another.png", {5.0f, 6.0f});
      content.asset.metallic = 0.5f;
      return {};
    }));
    const std::string copy = Utf8(project.dir / "material.copy");
    Require(document.WriteCopy(copy));
    Require(loaded.RestoreCopy(project.manager, copy, path));
    CHECK(loaded.Content() == document.Content());
    CHECK(loaded.IsDirty());
    Require(loaded.History().Undo());
    CHECK(loaded.Content() == edited);
  }
  SUBCASE("going back to the file can be undone") {
    Require(document.Edit("Metallic", [](MaterialContent &content) -> VoidResult {
      content.asset.metallic = 0.125f;
      return {};
    }));
    const MaterialContent unsaved = document.Content();
    Require(document.Revert(project.manager));
    CHECK(document.Content() == edited);
    CHECK_FALSE(document.IsDirty());
    Require(document.History().Undo());
    CHECK(document.Content() == unsaved);
    CHECK(document.IsDirty());
    Require(document.Save(project.manager));
    Require(loaded.Open(project.manager, path));
    CHECK(loaded.Content().asset.metallic == 0.125f);
  }
  SUBCASE("keys that the engine does not know are kept") {
    std::string text = ReadAll(file);
    text.insert(text.find('{') + 1u, "\n  \"studio_note\": \"keep me\",");
    std::ofstream(file, std::ios::binary) << text;
    Require(loaded.Open(project.manager, path));
    Require(loaded.Save(project.manager));
    CHECK(ReadAll(file).find("keep me") != std::string::npos);
    CHECK(ReadAll(file).find("textures/gone.png") != std::string::npos);
  }
  SUBCASE("a file that cannot be read leaves the open material") {
    std::ofstream(file, std::ios::binary) << "{ \"schema_version\": 99 }";
    CHECK_FALSE(loaded.Open(project.manager, path).has_value());
    CHECK(loaded.Content() == edited);
  }
}
