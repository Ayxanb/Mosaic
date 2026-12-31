#include <doctest.h>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/clip_sampling.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/montage.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/ecs/world.hpp>

#include "anim_graph_builder.hpp"

#include <filesystem>
#include <fstream>

/* GPU-free coverage for the node-graph core: compile/validate + topological
   sort, the blend-space weight math, end-to-end evaluation of
   source/blend/result nodes, and the .animgraph round-trip. The evaluator is
   ECS-free so it runs entirely on the CPU here. */

using namespace mosaic;
namespace anim = mosaic::animation;

namespace {

/* Loads through a mount, the only path LoadGraph supports. */
Result<anim::AnimGraphAsset> LoadGraphFile(const std::filesystem::path &file) {
  Assets mounts;
  REQUIRE(mounts.MountDirectory("test", file.parent_path().generic_string()).has_value());
  return anim::LoadGraph(mounts, file.filename().generic_string());
}

/* File-local locomotion state machine fixture for round-trip & validation tests. */
anim::AnimGraphAsset MakeTestLocomotionGraph() {
  using namespace mosaic::animation;
  AnimGraphAsset a;
  a.variables = {
      {"speed", VarType::Float, glm::vec4(0.0f)},
      {"grounded", VarType::Bool, glm::vec4(1.0f)},
      {"vertical_speed", VarType::Float, glm::vec4(0.0f)},
      {"jump", VarType::Trigger, glm::vec4(0.0f)},
      {"crouching", VarType::Bool, glm::vec4(0.0f)},
  };

  GraphNode idle;
  idle.kind = NodeKind::ClipSampler;
  idle.name = "Idle";
  idle.clip = "Idle";

  GraphNode loco;
  loco.kind = NodeKind::BlendSpace1D;
  loco.name = "Locomotion";
  loco.x_var = "speed";
  loco.sync_group = "locomotion";
  loco.samples_1d = {{"Idle", 0.0f}, {"Walk", 1.5f}, {"Run", 4.0f}};

  GraphNode jump;
  jump.kind = NodeKind::ClipSampler;
  jump.name = "Jump";
  jump.clip = "Jump";
  jump.loop = false;

  GraphNode fall;
  fall.kind = NodeKind::ClipSampler;
  fall.name = "Fall";
  fall.clip = "Fall";

  GraphNode land;
  land.kind = NodeKind::ClipSampler;
  land.name = "Land";
  land.clip = "Land";
  land.loop = false;

  GraphNode sm;
  sm.kind = NodeKind::StateMachine;
  sm.name = "Locomotion SM";
  sm.inputs = {0, 1, 2, 3, 4};
  sm.states.emplace_back("Idle");
  sm.states.emplace_back("Locomotion");
  sm.states.emplace_back("Jump");
  sm.states.emplace_back("Fall");
  sm.states.emplace_back("Land");
  sm.default_state = 0;

  enum { S_Idle, S_Loco, S_Jump, S_Fall, S_Land };
  const u32 kAny = TransitionDesc::kAnyState;
  auto tr = [](u32 from, u32 to, std::vector<Condition> c, f32 dur, f32 exit = 0.0f) {
    TransitionDesc t;
    t.from = from;
    t.to = to;
    t.conditions = std::move(c);
    t.duration = dur;
    t.exit_time = exit;
    return t;
  };
  sm.transitions = {
      tr(S_Idle, S_Loco, {{"speed", Compare::Greater, 0.1f}}, 0.15f),
      tr(S_Loco, S_Idle, {{"speed", Compare::Less, 0.1f}}, 0.15f),
      tr(kAny, S_Jump, {{"jump", Compare::TriggerSet, 0.0f}}, 0.10f),
      tr(S_Idle, S_Fall,
         {{"grounded", Compare::IsFalse, 0.0f}, {"vertical_speed", Compare::Less, -0.5f}}, 0.15f),
      tr(S_Loco, S_Fall,
         {{"grounded", Compare::IsFalse, 0.0f}, {"vertical_speed", Compare::Less, -0.5f}}, 0.15f),
      tr(S_Jump, S_Fall, {{"vertical_speed", Compare::Less, 0.0f}}, 0.15f),
      tr(S_Jump, S_Land, {{"grounded", Compare::IsTrue, 0.0f}}, 0.10f, 0.2f),
      tr(S_Fall, S_Land, {{"grounded", Compare::IsTrue, 0.0f}}, 0.10f),
      tr(S_Land, S_Fall, {{"grounded", Compare::IsFalse, 0.0f}}, 0.10f),
      tr(S_Land, S_Loco, {{"speed", Compare::Greater, 0.1f}}, 0.15f, 0.25f),
      tr(S_Land, S_Idle, {}, 0.15f, 0.8f),
  };

  GraphNode result;
  result.kind = NodeKind::Result;
  result.name = "Result";
  result.inputs = {5};

  a.nodes = {std::move(idle), std::move(loco), std::move(jump),  std::move(fall),
             std::move(land), std::move(sm),   std::move(result)};
  a.result_node = 6;
  return a;
}

/* One-joint skeleton (identity bind). */
assets::SkeletonAsset OneJoint() {
  assets::SkeletonAsset s;
  s.joint_names = {"root"};
  s.parent_indices = {-1};
  s.local_bind_poses = {glm::mat4(1.0f)};
  s.inverse_bind_matrices = {glm::mat4(1.0f)};
  s.global_inverse = glm::mat4(1.0f);
  return s;
}

/* A clip that holds the single joint at a constant +X offset (one position
 * key). */
assets::AnimationClip ConstClip(const char *name, f32 x) {
  assets::AnimationClip c;
  c.name = name;
  c.duration = 1.0f;
  assets::JointTrack t;
  t.joint_index = 0;
  t.pos_times = {0.0f};
  t.positions = {{x, 0, 0}};
  c.tracks.push_back(std::move(t));
  return c;
}

std::vector<assets::AnimationClip> LocomotionClips() {
  return {ConstClip("Idle", 0.0f), ConstClip("Walk", 1.0f), ConstClip("Run", 2.0f)};
}

/* A clip whose root joint travels linearly from origin to +Z `dist` over its 1s
   duration, so the extracted root-motion delta over a phase step is `dist *
   Δphase` - used to check root-motion blending. */
assets::AnimationClip MovingClip(const char *name, f32 dist) {
  assets::AnimationClip c;
  c.name = name;
  c.duration = 1.0f;
  assets::JointTrack t;
  t.joint_index = 0;
  t.pos_times = {0.0f, 1.0f};
  t.positions = {{0, 0, 0}, {0, 0, dist}};
  c.tracks.push_back(std::move(t));
  return c;
}

} /* namespace */

TEST_CASE("AnimGraph compile: valid graph topo-sorts children before parents") {
  anim::AnimGraphAsset a;
  /* id0 Result <- id2 Blend(id1 A, id3 B) */
  a.nodes.resize(4);
  a.nodes[0].kind = anim::NodeKind::Result;
  a.nodes[0].inputs = {2};
  a.nodes[1].kind = anim::NodeKind::ClipSampler;
  a.nodes[1].clip = "A";
  a.nodes[2].kind = anim::NodeKind::Blend;
  a.nodes[2].inputs = {1, 3};
  a.nodes[3].kind = anim::NodeKind::ClipSampler;
  a.nodes[3].clip = "B";
  a.result_node = 0;

  const auto r = anim::Compile(a);
  REQUIRE(r.has_value());
  const anim::AnimGraphDef &def = *r;
  CHECK(def.nodes.size() == 4u);
  CHECK(def.nodes[def.result_index].kind == anim::NodeKind::Result);
  /* Topological invariant: every node's inputs precede it in the sorted array.
   */
  for (u32 i = 0; i < def.nodes.size(); ++i)
    for (u32 in : def.nodes[i].inputs)
      CHECK(in < i);
}

TEST_CASE("AnimGraph compile: rejects cycles, bad inputs, and a non-Result root") {
  {
    anim::AnimGraphAsset a;
    a.nodes.resize(2);
    a.nodes[0].kind = anim::NodeKind::Result;
    a.nodes[0].inputs = {1};
    a.nodes[1].kind = anim::NodeKind::Blend;
    a.nodes[1].inputs = {0}; /* 0->1->0 */
    a.result_node = 0;
    CHECK_FALSE(anim::Compile(a).has_value());
  }
  {
    anim::AnimGraphAsset a;
    a.nodes.resize(1);
    a.nodes[0].kind = anim::NodeKind::Result;
    a.nodes[0].inputs = {99};
    a.result_node = 0;
    CHECK_FALSE(anim::Compile(a).has_value());
  }
  {
    anim::AnimGraphAsset a;
    a.nodes.resize(1);
    a.nodes[0].kind = anim::NodeKind::ClipSampler;
    a.result_node = 0; /* not a Result node */
    CHECK_FALSE(anim::Compile(a).has_value());
  }
}

TEST_CASE("AnimGraph: BlendSpace1D weights bracket and clamp") {
  std::vector<anim::BlendSample1D> s = {{"Idle", 0.0f}, {"Walk", 1.5f}, {"Run", 4.0f}};
  std::vector<f32> w;

  anim::EvalBlendSpace1D(s, -1.0f, w); /* below first -> Idle */
  CHECK(w[0] == doctest::Approx(1.0f));
  anim::EvalBlendSpace1D(s, 10.0f, w); /* above last -> Run */
  CHECK(w[2] == doctest::Approx(1.0f));
  anim::EvalBlendSpace1D(s, 0.75f, w); /* halfway Idle<->Walk */
  CHECK(w[0] == doctest::Approx(0.5f));
  CHECK(w[1] == doctest::Approx(0.5f));
  CHECK(w[2] == doctest::Approx(0.0f));
}

TEST_CASE("AnimGraph: BlendSpace2D resolves to a single clip on a sample point") {
  std::vector<anim::BlendSample2D> s = {{"C", 0.0f, 0.0f}, {"F", 0.0f, 1.0f}, {"R", 1.0f, 0.0f}};
  std::vector<f32> w;
  anim::EvalBlendSpace2D(s, 0.0f, 1.0f, w); /* exactly on "F" */
  CHECK(w[1] == doctest::Approx(1.0f));
  CHECK(w[0] == doctest::Approx(0.0f));

  anim::EvalBlendSpace2D(s, 0.0f, 0.5f, w); /* between C and F */
  CHECK(w[0] + w[1] + w[2] == doctest::Approx(1.0f));
  CHECK(w[2] == doctest::Approx(0.0f)); /* R off the C-F segment gets no weight */
}

TEST_CASE("AnimGraph evaluate: ClipSampler -> Result samples the named clip") {
  anim::AnimGraphAsset a;
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Walk";
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);

  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const auto clips = LocomotionClips();
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(1.0f)); /* Walk holds +1 X */
}

TEST_CASE("AnimGraph evaluate: BlendSpace1D blends by the speed variable") {
  anim::AnimGraphAsset a;
  a.variables.push_back({"speed", anim::VarType::Float, glm::vec4(0.0f)});
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::BlendSpace1D;
  a.nodes[0].x_var = "speed";
  a.nodes[0].samples_1d = {{"Idle", 0.0f}, {"Walk", 1.5f}, {"Run", 4.0f}};
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);

  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const auto clips = LocomotionClips();

  ctx.SetFloat("speed", 0.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f)); /* Idle */

  ctx.SetFloat("speed", 1.5f);
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(1.0f)); /* Walk */

  ctx.SetFloat("speed", 0.75f);
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(0.5f)); /* halfway Idle<->Walk */
}

TEST_CASE("AnimGraph evaluate: Blend node lerps two source poses by a variable") {
  anim::AnimGraphAsset a;
  a.variables.push_back({"w", anim::VarType::Float, glm::vec4(0.0f)});
  a.nodes.resize(4);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Idle";
  a.nodes[1].kind = anim::NodeKind::ClipSampler;
  a.nodes[1].clip = "Run"; /* +2 X */
  a.nodes[2].kind = anim::NodeKind::Blend;
  a.nodes[2].inputs = {0, 1};
  a.nodes[2].weight_var = "w";
  a.nodes[3].kind = anim::NodeKind::Result;
  a.nodes[3].inputs = {2};
  a.result_node = 3;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const auto clips = LocomotionClips();

  ctx.SetFloat("w", 0.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f));

  ctx.SetFloat("w", 1.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(2.0f));

  ctx.SetFloat("w", 0.5f);
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(1.0f));
}

TEST_CASE("AnimGraph: .animgraph save/load round-trips the state machine template") {
  anim::AnimGraphAsset a = MakeTestLocomotionGraph();
  const std::filesystem::path p =
      std::filesystem::temp_directory_path() / "test_locomotion.animgraph";

  REQUIRE(anim::SaveGraph(a, p));
  auto loaded = LoadGraphFile(p);
  REQUIRE(loaded.has_value());
  anim::AnimGraphAsset b = std::move(*loaded);

  CHECK(b.result_node == a.result_node);
  REQUIRE(b.variables.size() == 5u);
  CHECK(b.variables[0].name == "speed");
  CHECK(b.variables[3].type == anim::VarType::Trigger);
  REQUIRE(b.nodes.size() == a.nodes.size());

  /* The Locomotion blend space round-trips its samples + sync group. */
  CHECK(b.nodes[1].kind == anim::NodeKind::BlendSpace1D);
  CHECK(b.nodes[1].sync_group == "locomotion");
  REQUIRE(b.nodes[1].samples_1d.size() == 3u);

  /* The state machine round-trips states + transitions + conditions. */
  CHECK(b.nodes[5].kind == anim::NodeKind::StateMachine);
  REQUIRE(b.nodes[5].states.size() == 5u);
  CHECK(b.nodes[5].states[1].name == "Locomotion");
  REQUIRE(b.nodes[5].transitions.size() == 11u);
  REQUIRE(b.nodes[5].transitions[0].conditions.size() == 1u);
  CHECK(b.nodes[5].transitions[0].conditions[0].var == "speed");

  std::filesystem::remove(p);
}

TEST_CASE("AnimGraph: animation events fire on phase crossing") {
  anim::AnimGraphAsset a;
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Walk";
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);

  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();

  auto clips = LocomotionClips();
  /* Add events to the Walk clip */
  clips[1].events.push_back({0.5f, "footstep", "left"});
  clips[1].events.push_back({1.0f, "footstep", "right"});

  /* Evaluate exactly to the first event time */
  anim::Evaluate(def, ctx, skel, clips, 0.5f);
  REQUIRE(ctx.notifies.size() == 1u);
  CHECK(ctx.notifies[0].name == "footstep");
  CHECK(ctx.notifies[0].clip == "Walk");
  CHECK(ctx.notifies[0].slot.empty());
  CHECK(ctx.notifies[0].time == doctest::Approx(0.5f));
  CHECK(ctx.notifies[0].payload == "left");

  /* Advance past the second event */
  anim::Evaluate(def, ctx, skel, clips, 0.55f);
  REQUIRE(ctx.notifies.size() == 1u);
  CHECK(ctx.notifies[0].payload == "right");
}

TEST_CASE("AnimGraph validate: reference problems warn, structural problems reject") {
  anim::AnimGraphAsset a;
  a.variables.push_back({"speed", anim::VarType::Float, glm::vec4(0.0f)});
  a.nodes.resize(3);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Idle";
  a.nodes[1].kind = anim::NodeKind::StateMachine;
  a.nodes[1].inputs = {0};
  a.nodes[1].states.emplace_back("Idle");
  a.nodes[2].kind = anim::NodeKind::Result;
  a.nodes[2].inputs = {1};
  a.result_node = 2;

  /* Clean graph: no issues at all. */
  CHECK(anim::ValidateGraph(a).empty());

  /* A condition on an undeclared variable is a warning - the graph still
   * compiles. */
  a.nodes[1].states.emplace_back("Run");
  a.nodes[1].inputs.push_back(0);
  anim::TransitionDesc t;
  t.from = 0;
  t.to = 1;
  t.conditions = {{"missing_var", anim::Compare::Greater, 0.5f}};
  a.nodes[1].transitions.push_back(t);
  {
    const auto issues = anim::ValidateGraph(a);
    REQUIRE(issues.size() == 1u);
    CHECK(issues[0].severity == anim::IssueSeverity::Warning);
    CHECK(issues[0].node == 1u);
    CHECK(anim::Compile(a).has_value());
  }

  /* A transition to a missing state is an error - Compile refuses. */
  a.nodes[1].transitions[0].to = 7;
  {
    bool has_error = false;
    for (const anim::GraphIssue &i : anim::ValidateGraph(a))
      has_error |= i.severity == anim::IssueSeverity::Error;
    CHECK(has_error);
    CHECK_FALSE(anim::Compile(a).has_value());
  }
}

TEST_CASE("AnimGraph validate: flags instant-fire transitions and unreachable "
          "states") {
  anim::AnimGraphAsset a = MakeTestLocomotionGraph();
  CHECK(anim::ValidateGraph(a).empty()); /* the shipped template must be clean */

  /* An unconditional transition without an exit time fires every frame. */
  anim::TransitionDesc t;
  t.from = 0;
  t.to = 1;
  a.nodes[5].transitions.push_back(t);
  {
    const auto issues = anim::ValidateGraph(a);
    REQUIRE(issues.size() == 1u);
    CHECK(issues[0].severity == anim::IssueSeverity::Warning);
    CHECK(issues[0].message.find("fires immediately") != std::string::npos);
  }
  a.nodes[5].transitions.pop_back();

  /* A state no transition enters is dead content. */
  a.nodes[5].states.emplace_back("Orphan");
  a.nodes[5].inputs.push_back(0);
  {
    const auto issues = anim::ValidateGraph(a);
    REQUIRE(issues.size() == 1u);
    CHECK(issues[0].message.find("unreachable") != std::string::npos);
  }
}

TEST_CASE("AnimGraph validate: duplicate variable names are an error") {
  anim::AnimGraphAsset a;
  a.variables.push_back({"speed", anim::VarType::Float, glm::vec4(0.0f)});
  a.variables.push_back({"speed", anim::VarType::Bool, glm::vec4(0.0f)});
  a.nodes.resize(1);
  a.nodes[0].kind = anim::NodeKind::Result;
  a.result_node = 0;

  const auto r = anim::Compile(a);
  CHECK_FALSE(r.has_value());
  CHECK(r.error().message.find("duplicate") != std::string::npos);
}

TEST_CASE("AnimGraph: FootIK locking tunables round-trip through .animgraph") {
  anim::AnimGraphAsset a;
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::FootIK;
  a.nodes[0].foot_lock_distance = 0.3f;
  a.nodes[0].foot_unlock_speed = 4.0f;
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;

  const std::filesystem::path p = std::filesystem::temp_directory_path() / "test_footik.animgraph";
  REQUIRE(anim::SaveGraph(a, p));
  auto loaded = LoadGraphFile(p);
  REQUIRE(loaded.has_value());
  anim::AnimGraphAsset b = std::move(*loaded);
  CHECK(b.nodes[0].foot_lock_distance == doctest::Approx(0.3f));
  CHECK(b.nodes[0].foot_unlock_speed == doctest::Approx(4.0f));
  std::filesystem::remove(p);
}

TEST_CASE("AnimGraph: BlendSpace1D samples are sorted at compile time") {
  anim::AnimGraphAsset a;
  a.variables.push_back({"speed", anim::VarType::Float, glm::vec4(0.0f)});
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::BlendSpace1D;
  a.nodes[0].x_var = "speed";
  a.nodes[0].samples_1d = {{"Run", 4.0f}, {"Idle", 0.0f}, {"Walk", 1.5f}}; /* unsorted */
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);

  /* Verify the compiled samples are sorted by threshold. */
  REQUIRE(def.nodes[0].samples_1d.size() == 3u);
  CHECK(def.nodes[0].samples_1d[0].threshold == 0.0f);
  CHECK(def.nodes[0].samples_1d[0].clip == "Idle");
  CHECK(def.nodes[0].samples_1d[1].threshold == 1.5f);
  CHECK(def.nodes[0].samples_1d[1].clip == "Walk");
  CHECK(def.nodes[0].samples_1d[2].threshold == 4.0f);
  CHECK(def.nodes[0].samples_1d[2].clip == "Run");

  /* Evaluation still produces correct weights (Idle at speed=0). */
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const auto clips = LocomotionClips();
  ctx.SetFloat("speed", 0.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f)); /* Idle */
}

TEST_CASE("AnimGraphBuilder: simple clip -> result compiles and evaluates") {
  anim::AnimGraphBuilder builder("Simple");
  const auto clip = builder.Clip({.clip = "Anim", .name = "MyClip"});
  auto built = std::move(builder).Build(clip);
  REQUIRE(built.has_value());
  anim::AnimGraphAsset a = std::move(*built);
  REQUIRE(a.nodes.size() >= 2u);
  /* Should have at least the clip node and the auto-generated Result. */
  bool has_result = false;
  bool has_clip = false;
  for (const anim::GraphNode &n : a.nodes) {
    if (n.kind == anim::NodeKind::Result)
      has_result = true;
    if (n.kind == anim::NodeKind::ClipSampler && n.clip == "Anim")
      has_clip = true;
  }
  CHECK(has_result);
  CHECK(has_clip);

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  CHECK(compiled->nodes.size() >= 2u);
}

TEST_CASE("AnimGraphBuilder: variables are registered") {
  anim::AnimGraphBuilder builder("Vars");
  builder.Float("speed", 3.0f).Bool("grounded", true).Trigger("jump");
  const auto root = builder.RefPose();
  auto built = std::move(builder).Build(root);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;
  REQUIRE(a.variables.size() == 3u);
  CHECK(a.variables[0].name == "speed");
  CHECK(a.variables[1].name == "grounded");
  CHECK(a.variables[2].name == "jump");
}

TEST_CASE("AnimGraphBuilder: BlendSpace1D with samples") {
  anim::AnimGraphBuilder builder("BS1D");
  builder.Float("speed", 0.0f);
  const auto bs_id =
      builder.BlendSpace1D({.x_var = "speed",
                            .samples = {{"Idle", 0.0f}, {"Walk", 1.5f}, {"Run", 4.0f}},
                            .name = "Move"});
  auto built = std::move(builder).Build(bs_id);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;
  REQUIRE(a.nodes.size() >= 1u);
  const anim::GraphNode &bs = a.nodes[0];
  CHECK(bs.kind == anim::NodeKind::BlendSpace1D);
  CHECK(bs.x_var == "speed");
  REQUIRE(bs.samples_1d.size() == 3u);
  CHECK(bs.samples_1d[0].clip == "Idle");
  CHECK(bs.samples_1d[1].clip == "Walk");
  CHECK(bs.samples_1d[2].clip == "Run");
}

TEST_CASE("AnimGraphBuilder: BlendSpace2D with samples") {
  anim::AnimGraphBuilder builder("BS2D");
  builder.Float("x", 0.0f).Float("y", 0.0f);
  const auto bs_id = builder.BlendSpace2D(
      {.x_var = "x",
       .y_var = "y",
       .samples = {{"Center", 0.0f, 0.0f}, {"Up", 0.0f, 1.0f}, {"Right", 1.0f, 0.0f}},
       .name = "Aim"});
  auto built = std::move(builder).Build(bs_id);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;
  const anim::GraphNode &bs = a.nodes[0];
  CHECK(bs.kind == anim::NodeKind::BlendSpace2D);
  CHECK(bs.x_var == "x");
  CHECK(bs.y_var == "y");
  REQUIRE(bs.samples_2d.size() == 3u);
}

TEST_CASE("AnimGraphBuilder: Blend node") {
  /* Emit two clip nodes, then blend them. */
  anim::AnimGraphBuilder b("BlendTest");
  const auto id_a = b.Clip({.clip = "Idle", .name = "A"});
  const auto id_b = b.Clip({.clip = "Run", .name = "B"});
  b.Float("alpha", 0.5f);
  const auto mix = b.Blend({.a = id_a, .b = id_b, .weight_var = "alpha", .name = "Mix"});
  auto built = std::move(b).Build(mix);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;

  /* Should have A, B, Blend, and auto-Result. */
  CHECK(a.nodes.size() >= 4u);
  const anim::GraphNode &blend = a.nodes[2];
  CHECK(blend.kind == anim::NodeKind::Blend);
  CHECK(blend.weight_var == "alpha");
}

TEST_CASE("AnimGraphBuilder: StateMachine lambda compiles") {
  anim::AnimGraphBuilder builder("SMTest");
  builder.Float("speed", 0.0f).Bool("grounded", true);
  const auto idle = builder.Clip({.clip = "Idle", .loop = true});
  const auto walk = builder.Clip({.clip = "Walk", .loop = true});
  const auto sm = builder.StateMachine(
      {.states = {{"Idle", idle}, {"Walk", walk}},
       .transitions = {{.from = 0,
                        .to = 1,
                        .conditions = {{"speed", anim::Compare::Greater, 0.5f}},
                        .duration = 0.15f},
                       {.from = 1,
                        .to = 0,
                        .conditions = {{"speed", anim::Compare::Less, 0.3f}},
                        .duration = 0.15f}},
       .name = "Locomotion"});
  auto built = std::move(builder).Build(sm);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;

  /* Compile must succeed. */
  auto r = anim::Compile(a);
  REQUIRE(r.has_value());
  const anim::AnimGraphDef &def = *r;

  /* Verify the SM node exists with 2 states. */
  bool found_sm = false;
  for (const anim::GraphNode &n : def.nodes) {
    if (n.kind == anim::NodeKind::StateMachine) {
      found_sm = true;
      CHECK(n.states.size() == 2u);
      CHECK(n.states[0].name == "Idle");
      CHECK(n.states[1].name == "Walk");
      CHECK(n.transitions.size() == 2u);
      break;
    }
  }
  CHECK(found_sm);
}

TEST_CASE("AnimGraphBuilder: StateMachine with Any transition") {
  anim::AnimGraphBuilder builder("AnySM");
  builder.Float("speed", 0.0f).Trigger("hit");
  const auto idle = builder.Clip({.clip = "Idle"});
  const auto walk = builder.Clip({.clip = "Walk"});
  const auto hit = builder.Clip({.clip = "HitReact", .loop = false});
  const auto sm = builder.StateMachine(
      {.states = {{"Idle", idle}, {"Walk", walk}, {"Hit", hit}},
       .transitions = {{.from = 0,
                        .to = 1,
                        .conditions = {{"speed", anim::Compare::Greater, 0.5f}},
                        .duration = 0.2f},
                       {.from = 1,
                        .to = 0,
                        .conditions = {{"speed", anim::Compare::Less, 0.3f}},
                        .duration = 0.2f},
                       {.from = anim::TransitionDesc::kAnyState,
                        .to = 2,
                        .conditions = {{"hit", anim::Compare::TriggerSet, 0.0f}},
                        .duration = 0.1f,
                        .mode = anim::TransitionMode::Inertialize}},
       .name = "Combat"});
  auto built = std::move(builder).Build(sm);
  REQUIRE(built.has_value());

  REQUIRE(anim::Compile(*built).has_value());
}

TEST_CASE("AnimGraphBuilder: IK nodes") {
  anim::AnimGraphBuilder builder("IKTest");
  builder.Vec3("target", {0, 1, 0});
  const auto pose = builder.RefPose();
  const auto ik_id = builder.TwoBoneIK({.input = pose,
                                        .joint_a = "shoulder",
                                        .joint_b = "elbow",
                                        .joint_c = "wrist",
                                        .target_var = "target",
                                        .name = "ArmIK"});
  auto built = std::move(builder).Build(ik_id);
  REQUIRE(built.has_value());
  const anim::GraphNode &ik = built->nodes[ik_id.index];
  CHECK(ik.kind == anim::NodeKind::TwoBoneIK);
  CHECK(ik.joint_a == "shoulder");
  CHECK(ik.joint_b == "elbow");
  CHECK(ik.joint_c == "wrist");
  CHECK(ik.target_var == "target");
}

TEST_CASE("AnimGraphBuilder: FootIK with locking params") {
  anim::AnimGraphBuilder builder("FootIKTest");
  builder.Vec3("left_foot", {0, 0, 0}).Vec3("right_foot", {0, 0, 0});
  const auto pose = builder.RefPose();
  const auto ik_id = builder.FootIK({.input = pose,
                                     .left_a = "left_hip",
                                     .left_b = "left_knee",
                                     .left_c = "left_ankle",
                                     .right_a = "right_hip",
                                     .right_b = "right_knee",
                                     .right_c = "right_ankle",
                                     .target_var = "left_foot",
                                     .target_var2 = "right_foot",
                                     .name = "Legs",
                                     .lock_distance = 0.2f,
                                     .unlock_speed = 10.0f});
  auto built = std::move(builder).Build(ik_id);
  REQUIRE(built.has_value());
  const anim::GraphNode &ik = built->nodes[ik_id.index];
  CHECK(ik.kind == anim::NodeKind::FootIK);
  CHECK(ik.foot_lock_distance == doctest::Approx(0.2f));
  CHECK(ik.foot_unlock_speed == doctest::Approx(10.0f));
}

TEST_CASE("AnimGraphBuilder: LookAt node") {
  anim::AnimGraphBuilder builder("LookAtTest");
  builder.Vec3("look_target", {0, 0, 1});
  const auto pose = builder.RefPose();
  const auto ik_id = builder.LookAt({.input = pose,
                                     .joint = "head",
                                     .target_var = "look_target",
                                     .look_axis = {0, 0, 1},
                                     .name = "HeadAim"});
  auto built = std::move(builder).Build(ik_id);
  REQUIRE(built.has_value());
  const anim::GraphNode &ik = built->nodes[ik_id.index];
  CHECK(ik.kind == anim::NodeKind::LookAt);
  CHECK(ik.target_var == "look_target");
}

TEST_CASE("AnimGraphBuilder: LayeredBlend with additive layers") {
  anim::AnimGraphBuilder b("LayerTest");
  const auto base_id = b.Clip({.clip = "Idle", .name = "Base"});
  const auto overlay_id = b.Clip({.clip = "Aim", .name = "Overlay"});
  b.Float("aim_weight", 0.0f);
  const auto lb_id = b.LayeredBlend(
      {.base = base_id,
       .overlays = {{overlay_id, {.mask = "aim", .weight_var = "aim_weight", .additive = false}}},
       .name = "UpperBody"});
  auto built = std::move(b).Build(lb_id);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;

  CHECK(a.nodes.size() >= 4u);
  const anim::GraphNode &lb = a.nodes[a.nodes.size() - 2]; /* before auto-Result */
  CHECK(lb.kind == anim::NodeKind::LayeredBlend);
}

TEST_CASE("AnimGraphBuilder: Additive node") {
  anim::AnimGraphBuilder b("AddTest");
  const auto base_id = b.Clip({.clip = "Idle", .name = "Base"});
  const auto add_id = b.Clip({.clip = "Breathing", .name = "Add"});
  b.Float("breath", 0.0f);
  const auto additive_id =
      b.Additive({.base = base_id, .additive = add_id, .weight_var = "breath"});
  auto built = std::move(b).Build(additive_id);
  REQUIRE(built.has_value());
  CHECK(built->nodes.size() >= 3u);
}

TEST_CASE("AnimGraphBuilder: Mask definition") {
  anim::AnimGraphBuilder builder("MaskTest");
  builder.Mask({.name = "upper_body", .default_weight = 0.0f, .entries = {{"spine", 1.0f, true}}});
  const auto root = builder.RefPose();
  auto built = std::move(builder).Build(root);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;
  REQUIRE(a.masks.size() == 1u);
  CHECK(a.masks[0].name == "upper_body");
  CHECK(a.masks[0].default_weight == doctest::Approx(0.0f));
  REQUIRE(a.masks[0].entries.size() == 1u);
  CHECK(a.masks[0].entries[0].joint == "spine");
  CHECK(a.masks[0].entries[0].include_descendants == true);
}

TEST_CASE("AnimGraphBuilder: duplicate variables are silently deduplicated") {
  anim::AnimGraphBuilder builder("DupVars");
  builder.Float("speed", 1.0f).Float("speed", 2.0f); /* duplicate - ignored */
  const auto root = builder.RefPose();
  auto built = std::move(builder).Build(root);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;
  REQUIRE(a.variables.size() == 1u);
  CHECK(a.variables[0].default_value.x == doctest::Approx(1.0f)); /* first wins */
}

TEST_CASE("AnimGraphBuilder: RefPose and empty build") {
  anim::AnimGraphBuilder builder("EmptyGraph");
  const auto root = builder.RefPose();
  auto built = std::move(builder).Build(root);
  REQUIRE(built.has_value());
  const anim::AnimGraphAsset &a = *built;
  /* Should produce at least a Result. */
  CHECK(a.nodes.size() >= 1u);
  bool has_result = false;
  for (const anim::GraphNode &n : a.nodes)
    if (n.kind == anim::NodeKind::Result)
      has_result = true;
  CHECK(has_result);
}

TEST_CASE("AnimGraph: a nested sub-state-machine flattens into the parent and "
          "compiles") {
  /* Sub-graph: Idle clip -> Result. */
  anim::AnimGraphAsset sub;
  sub.nodes.resize(2);
  sub.nodes[0].kind = anim::NodeKind::ClipSampler;
  sub.nodes[0].clip = "Idle";
  sub.nodes[1].kind = anim::NodeKind::Result;
  sub.nodes[1].inputs = {0};
  sub.result_node = 1;

  /* Parent SM: state 0 is a plain clip, state 1 nests `sub`. */
  anim::AnimGraphAsset a;
  a.nodes.resize(3);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Walk";
  a.nodes[1].kind = anim::NodeKind::StateMachine;
  a.nodes[1].inputs = {0, 0}; /* state 1's input is rewired by the flatten pass */
  a.nodes[1].states.emplace_back("Walking");
  a.nodes[1].states.emplace_back("Nested");
  a.sub_graphs.push_back(std::move(sub));
  a.nodes[1].states[1].sub_graph_index = static_cast<u32>(a.sub_graphs.size() - 1u);
  a.nodes[1].default_state = 0;
  a.nodes[2].kind = anim::NodeKind::Result;
  a.nodes[2].inputs = {1};
  a.result_node = 2;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  /* The sub-graph's two nodes were appended: 3 parent + 2 sub = 5. */
  CHECK(def.nodes.size() == 5u);

  /* Evaluating the flattened graph produces a full-length pose without touching
   * sub_sm. */
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  auto clips = LocomotionClips();
  anim::Evaluate(def, ctx, skel, clips, 0.1f);
  CHECK(ctx.output.Size() == skel.JointCount());
}

TEST_CASE("AnimGraph: nested sub-graphs round-trip through .animgraph and still compile") {
  anim::AnimGraphAsset sub;
  sub.nodes.resize(2);
  sub.nodes[0].kind = anim::NodeKind::ClipSampler;
  sub.nodes[0].clip = "Walk";
  sub.nodes[1].kind = anim::NodeKind::Result;
  sub.nodes[1].inputs = {0};
  sub.result_node = 1;

  anim::AnimGraphAsset a;
  a.sub_graphs.push_back(sub);
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::StateMachine;
  a.nodes[0].states.emplace_back("Nested", 0u);
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;

  const auto p = std::filesystem::temp_directory_path() / "test_subgraph.animgraph";
  REQUIRE(anim::SaveGraph(a, p));
  auto loaded = LoadGraphFile(p);
  REQUIRE(loaded.has_value());
  REQUIRE(loaded->sub_graphs.size() == 1u);
  CHECK(loaded->sub_graphs[0].nodes[0].clip == "Walk");
  CHECK(loaded->nodes[0].states[0].sub_graph_index == 0u);
  auto compiled = anim::Compile(*loaded);
  REQUIRE(compiled.has_value());
  CHECK(compiled->nodes.size() == 4u);
  std::filesystem::remove(p);
}

TEST_CASE("AnimGraph: LoadGraph rejects unknown enum ordinals") {
  const auto p = std::filesystem::temp_directory_path() / "test_badenum.animgraph";
  const auto loads = [&p](std::string_view variables, std::string_view nodes) {
    {
      std::ofstream f(p);
      f << R"({"version":2,"result_node":0,"variables":[)" << variables << R"(],"nodes":[)" << nodes
        << "]}";
    }
    return LoadGraphFile(p).has_value();
  };
  CHECK(loads(R"({"name":"v","type":5})", R"({"kind":12})"));
  CHECK_FALSE(loads(R"({"name":"v","type":6})", ""));
  CHECK_FALSE(loads("", R"({"kind":13})"));
  CHECK_FALSE(loads("", R"({"kind":-1})"));
  CHECK_FALSE(loads("", R"({"kind":5,"transitions":[{"mode":9}]})"));
  CHECK_FALSE(loads("", R"({"kind":5,"transitions":[{"conditions":[{"op":99}]}]})"));
  std::filesystem::remove(p);
}

TEST_CASE("AnimGraph: Compile bounds the expansion of shared nested sub-graphs") {
  anim::AnimGraphAsset level;
  level.nodes.resize(1);
  level.nodes[0].kind = anim::NodeKind::Result;
  for (u32 depth = 0; depth < 12u; ++depth) { /* 8 references per level: 8^12 copies */
    anim::AnimGraphAsset parent;
    parent.nodes.resize(2);
    parent.nodes[0].kind = anim::NodeKind::StateMachine;
    for (u32 s = 0; s < 8u; ++s)
      parent.nodes[0].states.emplace_back("s", 0u);
    parent.nodes[1].kind = anim::NodeKind::Result;
    parent.nodes[1].inputs = {0};
    parent.result_node = 1;
    parent.sub_graphs.push_back(std::move(level));
    level = std::move(parent);
  }
  CHECK_FALSE(anim::Compile(level).has_value());
}

TEST_CASE("UpdateAnimation loads graph_path through Assets and reports a missing service") {
  anim::AnimGraphAsset a;
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Walk";
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;
  const auto p = std::filesystem::temp_directory_path() / "test_component.animgraph";
  REQUIRE(anim::SaveGraph(a, p));
  Assets mounts;
  REQUIRE(mounts.MountDirectory("test", p.parent_path().generic_string()).has_value());

  const auto run = [&](const Assets *service) {
    ecs::World world;
    const ecs::Entity e = world.Create();
    world.Add<ecs::SkeletonComponent>(e).skeleton = OneJoint();
    world.Add<ecs::AnimatorComponent>(e).clips = LocomotionClips();
    world.Add<ecs::AnimationGraphComponent>(e).graph_path =
        assets::AssetRef("test_component.animgraph");
    anim::UpdateAnimation(world, 0.1f, service);
    const auto &gc = world.Get<ecs::AnimationGraphComponent>(e);
    return std::pair{gc.def != nullptr, gc.load_error.empty()};
  };
  CHECK(run(&mounts) == std::pair{true, true});
  CHECK(run(nullptr) == std::pair{false, false});
  std::filesystem::remove(p);
}

TEST_CASE("LoadAnimationEvents assigns events by clip name and keeps clips on error") {
  const auto p = std::filesystem::temp_directory_path() / "test_walk.animevents";
  Assets mounts;
  REQUIRE(mounts.MountDirectory("test", p.parent_path().generic_string()).has_value());
  auto clips = LocomotionClips();
  {
    std::ofstream f(p);
    f << R"([{"clip":"Walk","events":[{"time":0.35,"name":"footstep","payload":"left"}]}])";
  }
  REQUIRE(anim::LoadAnimationEvents(mounts, "test_walk.animevents", clips).has_value());
  REQUIRE(clips[1].events.size() == 1u);
  CHECK(clips[1].events[0].payload == "left");
  {
    std::ofstream f(p);
    f << "not json";
  }
  CHECK_FALSE(anim::LoadAnimationEvents(mounts, "test_walk.animevents", clips).has_value());
  CHECK(clips[1].events.size() == 1u);
  std::filesystem::remove(p);
  CHECK_FALSE(anim::LoadAnimationEvents(mounts, "test_walk.animevents", clips).has_value());
}

TEST_CASE("AnimGraph: blend-space root motion is weight-blended across "
          "contributing clips") {
  /* BlendSpace1D over Slow(+1/s) and Fast(+3/s), root-motion enabled, driven by
   * "speed". */
  anim::AnimGraphAsset a;
  a.variables.push_back({"speed", anim::VarType::Float, glm::vec4(0.0f)});
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::BlendSpace1D;
  a.nodes[0].x_var = "speed";
  a.nodes[0].root_motion = true;
  a.nodes[0].samples_1d = {{"Slow", 0.0f}, {"Fast", 1.0f}};
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);

  anim::AnimGraphContext ctx;
  ctx.Init(def);
  ctx.SetFloat("speed", 0.5f); /* exact 50/50 tie between Slow and Fast */
  const auto skel = OneJoint();
  std::vector<assets::AnimationClip> clips = {MovingClip("Slow", 1.0f), MovingClip("Fast", 3.0f)};

  anim::Evaluate(def, ctx, skel, clips, 0.1f); /* Δphase ≈ 0.1 (both clips 1s) */
  REQUIRE(ctx.root_motion_set);
  /* Blended: 0.5·(1·0.1) + 0.5·(3·0.1) = 0.2, not the dominant-only 0.1. */
  CHECK(ctx.root_translation.z == doctest::Approx(0.2f).epsilon(0.05f));
}

TEST_CASE("AnimGraph: LoadGraph rejects out-of-window format versions") {
  const auto write = [](const std::filesystem::path &p, int version) {
    std::ofstream f(p);
    f << R"({"version":)" << version << R"(,"result_node":0,"variables":[],"nodes":[],"masks":[]})";
  };
  const auto p = std::filesystem::temp_directory_path() / "test_badversion.animgraph";

  write(p, 999); /* newer than this build reads */
  CHECK_FALSE(LoadGraphFile(p).has_value());
  write(p, 0); /* non-positive */
  CHECK_FALSE(LoadGraphFile(p).has_value());
  write(p, 1); /* current - accepted */
  CHECK(LoadGraphFile(p).has_value());
  std::filesystem::remove(p);
}

TEST_CASE("AnimGraph: values and montages set before the first Evaluate survive it") {
  anim::AnimGraphAsset a;
  a.variables = {{"speed", anim::VarType::Float, glm::vec4(1.0f)},
                 {"aim", anim::VarType::Vec2, glm::vec4(0.0f, 0.0f, 7.0f, 0.0f)}};
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::RefPose;
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;
  const auto first = anim::Compile(a);
  const auto second = anim::Compile(a);
  REQUIRE(first.has_value());
  REQUIRE(second.has_value());

  anim::AnimGraphContext ctx;
  ctx.SetFloat("speed", 3.0f);
  ctx.SetVec2("aim", {4.0f, 5.0f});
  ctx.SetFloat("unknown", 2.0f);
  anim::PlayMontage(ctx, "upper", "Swing");
  anim::Evaluate(*first, ctx, assets::SkeletonAsset{}, {}, 0.0f);
  CHECK(ctx.GetFloat("speed") == 3.0f);
  CHECK(ctx.GetVec3("aim") == glm::vec3(4.0f, 5.0f, 7.0f));
  CHECK(ctx.VarIndex("unknown") == -1);
  CHECK(anim::IsMontagePlaying(ctx, "upper"));

  /* Another definition with the same node count starts from its own state. */
  anim::Evaluate(*second, ctx, assets::SkeletonAsset{}, {}, 0.0f);
  CHECK(ctx.GetFloat("speed") == 1.0f);
  CHECK_FALSE(anim::IsMontagePlaying(ctx, "upper"));
}

TEST_CASE("Reverse playback does not flood clip events and diamond subgraphs validate linearly") {
  assets::AnimationClip clip;
  clip.name = "walk";
  clip.duration = 1.0f;
  clip.events = {{0.5f, "step", ""}, {0.9f, "end", ""}};
  const std::vector<assets::AnimationClip> clips = {clip};

  anim::AnimGraphAsset a;
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "walk";
  a.nodes[0].speed = -1.0f;
  a.nodes[0].loop = true;
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;
  const auto def = anim::Compile(a);
  REQUIRE(def.has_value());
  anim::AnimGraphContext ctx;
  anim::Evaluate(*def, ctx, assets::SkeletonAsset{}, clips, 0.0f);
  ctx.node_state[0].phase = 0.8f;
  anim::Evaluate(*def, ctx, assets::SkeletonAsset{}, clips, 0.1f);
  CHECK(ctx.notifies.empty());
  anim::Evaluate(*def, ctx, assets::SkeletonAsset{}, clips, 0.3f);
  REQUIRE(ctx.notifies.size() == 1u);
  CHECK(ctx.notifies[0].name == "step");

  // Validate diamond sub-graph nesting without exponential recursion.
  anim::AnimGraphAsset cur;
  cur.variables = {{"go", anim::VarType::Bool, glm::vec4(0.0f)}};
  cur.nodes.resize(2);
  cur.nodes[0].kind = anim::NodeKind::RefPose;
  cur.nodes[1].kind = anim::NodeKind::Result;
  cur.nodes[1].inputs = {0};
  cur.result_node = 1;
  for (int i = 0; i < 20; ++i) {
    anim::AnimGraphAsset parent;
    parent.variables = cur.variables;
    parent.sub_graphs.push_back(std::move(cur));
    parent.nodes.resize(3);
    parent.nodes[0].kind = anim::NodeKind::RefPose;
    parent.nodes[1].kind = anim::NodeKind::StateMachine;
    parent.nodes[1].inputs = {0, 0};
    parent.nodes[1].states = {anim::StateDesc("a", 0u), anim::StateDesc("b", 0u)};
    parent.nodes[1].transitions = {{0, 1, {{"go", anim::Compare::IsTrue, 0.0f}}, 0.1f, 0.0f}};
    parent.nodes[2].kind = anim::NodeKind::Result;
    parent.nodes[2].inputs = {1};
    parent.result_node = 2;
    cur = std::move(parent);
  }
  const auto issues = anim::ValidateGraph(cur);
  CHECK(issues.empty());
}

TEST_CASE("AnimGraph: a long chain of nodes compiles, validates and evaluates") {
  constexpr u32 kNodes = 60'000u;
  anim::AnimGraphAsset a;
  a.nodes.resize(kNodes + 2u);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Walk";
  for (u32 i = 1u; i <= kNodes; ++i) {
    a.nodes[i].kind = anim::NodeKind::Blend;
    a.nodes[i].inputs = {i - 1u, i - 1u};
  }
  a.nodes[kNodes + 1u].kind = anim::NodeKind::Result;
  a.nodes[kNodes + 1u].inputs = {kNodes};
  a.result_node = kNodes + 1u;
  for (const auto &issue : anim::ValidateGraph(a))
    CHECK(issue.severity != anim::IssueSeverity::Error);
  const auto def = anim::Compile(a);
  REQUIRE(def.has_value());
  anim::AnimGraphContext ctx;
  anim::Evaluate(*def, ctx, OneJoint(), LocomotionClips(), 0.1f);
  CHECK(ctx.node_state.size() == a.nodes.size());

  a.nodes[1].inputs[1] = kNodes; /* closes a cycle through all of them */
  CHECK_FALSE(anim::Compile(a).has_value());
}

TEST_CASE("AnimGraph: a nested state keeps a sub-graph index inside its own graph") {
  anim::AnimGraphAsset nested;
  nested.nodes.resize(2);
  nested.nodes[0].kind = anim::NodeKind::StateMachine;
  nested.nodes[0].states = {anim::StateDesc("s", 0u)}; /* `nested` has no sub-graph 0 */
  nested.nodes[1].kind = anim::NodeKind::Result;
  nested.nodes[1].inputs = {0};
  nested.result_node = 1;
  anim::AnimGraphAsset a = nested;
  a.sub_graphs = {nested};
  CHECK_FALSE(anim::ValidateGraph(a).empty());
  const auto def = anim::Compile(a);
  if (def.has_value())
    CHECK(def->NodeCount() < 16u);
}

TEST_CASE("AnimGraph: a shared sub-graph reports its problems once") {
  anim::AnimGraphAsset level;
  level.nodes.resize(2);
  level.nodes[0].kind = anim::NodeKind::ClipSampler; /* a clip without a name */
  level.nodes[1].kind = anim::NodeKind::Result;
  level.nodes[1].inputs = {0};
  level.result_node = 1;
  const size_t own_issues = anim::ValidateGraph(level).size();
  for (u32 depth = 0u; depth < 6u; ++depth) {
    anim::AnimGraphAsset parent;
    parent.nodes.resize(2);
    parent.nodes[0].kind = anim::NodeKind::StateMachine;
    parent.nodes[0].states.assign(40u, anim::StateDesc("s", 0u));
    parent.nodes[1].kind = anim::NodeKind::Result;
    parent.nodes[1].inputs = {0};
    parent.result_node = 1;
    parent.sub_graphs = {std::move(level)};
    level = std::move(parent);
  }
  CHECK(anim::ValidateGraph(level).size() <= own_issues + 6u * 40u);
}

TEST_CASE("AnimGraph: Compile bounds the names that shared sub-graphs copy") {
  anim::AnimGraphAsset child;
  child.nodes.resize(2);
  child.nodes[0].kind = anim::NodeKind::ClipSampler;
  child.nodes[0].clip = std::string(1024u * 1024u, 'c');
  child.nodes[1].kind = anim::NodeKind::Result;
  child.nodes[1].inputs = {0};
  child.result_node = 1;
  anim::AnimGraphAsset a;
  a.nodes.resize(2);
  a.nodes[0].kind = anim::NodeKind::StateMachine;
  a.nodes[0].states.assign(300u, anim::StateDesc("s", 0u));
  a.nodes[1].kind = anim::NodeKind::Result;
  a.nodes[1].inputs = {0};
  a.result_node = 1;
  a.sub_graphs = {child};
  CHECK_FALSE(anim::Compile(a).has_value());
  a.nodes[0].states.resize(3u);
  CHECK(anim::Compile(a).has_value());
}
