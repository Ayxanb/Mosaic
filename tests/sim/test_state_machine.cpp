#include <doctest.h>

#include <mosaic/animation/anim_graph.hpp>

/* State-machine behaviour: condition-driven transitions, the cross-fade blend,
   the exit-time gate, Any-State + one-shot triggers, inertialized transitions,
   and sync-group phase sharing. */

using namespace mosaic;
namespace anim = mosaic::animation;

namespace {

assets::SkeletonAsset OneJoint() {
  assets::SkeletonAsset s;
  s.joint_names = {"root"};
  s.parent_indices = {-1};
  s.local_bind_poses = {glm::mat4(1.0f)};
  s.inverse_bind_matrices = {glm::mat4(1.0f)};
  s.global_inverse = glm::mat4(1.0f);
  return s;
}

/* Constant +X clip so the output pose identifies which clip/state is active. */
assets::AnimationClip ConstClip(const char *name, f32 x, f32 dur = 1.0f) {
  assets::AnimationClip c;
  c.name = name;
  c.duration = dur;
  assets::JointTrack t;
  t.joint_index = 0;
  t.pos_times = {0.0f};
  t.positions = {{x, 0, 0}};
  c.tracks.push_back(std::move(t));
  return c;
}

/* Two-state SM (Idle@0, Run@2) with speed-driven transitions; caller picks the
 * blend mode. */
anim::AnimGraphAsset TwoStateSM(anim::TransitionMode mode, f32 dur) {
  anim::AnimGraphAsset a;
  a.variables.push_back({"speed", anim::VarType::Float, glm::vec4(0.0f)});
  a.nodes.resize(4);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Idle";
  a.nodes[1].kind = anim::NodeKind::ClipSampler;
  a.nodes[1].clip = "Run";
  a.nodes[2].kind = anim::NodeKind::StateMachine;
  a.nodes[2].inputs = {0, 1};
  a.nodes[2].states.emplace_back("Idle");
  a.nodes[2].states.emplace_back("Run");
  anim::TransitionDesc t0;
  t0.from = 0;
  t0.to = 1;
  t0.duration = dur;
  t0.mode = mode;
  t0.conditions = {{"speed", anim::Compare::Greater, 0.1f}};
  anim::TransitionDesc t1;
  t1.from = 1;
  t1.to = 0;
  t1.duration = dur;
  t1.mode = mode;
  t1.conditions = {{"speed", anim::Compare::Less, 0.1f}};
  a.nodes[2].transitions = {t0, t1};
  a.nodes[3].kind = anim::NodeKind::Result;
  a.nodes[3].inputs = {2};
  a.result_node = 3;
  return a;
}

bool ctx_has_var(const anim::AnimGraphDef &def, const char *name) {
  for (const anim::AnimVar &v : def.variables)
    if (v.name == name)
      return true;
  return false;
}

} /* namespace */

TEST_CASE("SM: cross-fade transition blends source -> target by elapsed/duration") {
  auto compiled = anim::Compile(TwoStateSM(anim::TransitionMode::CrossFade, 0.2f));
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const std::vector<assets::AnimationClip> clips = {ConstClip("Idle", 0.0f),
                                                    ConstClip("Run", 2.0f)};

  ctx.SetFloat("speed", 0.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.0f);
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f)); /* Idle */

  ctx.SetFloat("speed", 1.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.1f); /* fires; half-way through 0.2s blend */
  CHECK(ctx.output[0].t.x == doctest::Approx(1.0f));

  anim::Evaluate(def, ctx, skel, clips, 0.1f); /* blend completes -> pure Run */
  CHECK(ctx.output[0].t.x == doctest::Approx(2.0f));
}

TEST_CASE("SM: exit-time gates a transition until the clip phase is reached") {
  anim::AnimGraphAsset a;
  a.nodes.resize(3);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "A"; /* loops, dur 1 */
  a.nodes[1].kind = anim::NodeKind::ClipSampler;
  a.nodes[1].clip = "B";
  a.nodes[2].kind = anim::NodeKind::Result;
  a.nodes[2].inputs = {3}; /* placeholder */
  /* Insert the SM as node 3 so Result(2) points at it. */
  anim::GraphNode sm;
  sm.kind = anim::NodeKind::StateMachine;
  sm.inputs = {0, 1};
  sm.states.emplace_back("A");
  sm.states.emplace_back("B");
  anim::TransitionDesc t;
  t.from = 0;
  t.to = 1;
  t.duration = 0.0f;
  t.exit_time = 0.5f; /* instant */
  sm.transitions = {t};
  a.nodes.push_back(sm);
  a.result_node = 2;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const std::vector<assets::AnimationClip> clips = {ConstClip("A", 0.0f), ConstClip("B", 5.0f)};

  for (int i = 0; i < 4; ++i)
    anim::Evaluate(def, ctx, skel, clips, 0.1f);     /* phase ≈ 0.4 */
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f)); /* still A */
  for (int i = 0; i < 2; ++i)
    anim::Evaluate(def, ctx, skel, clips, 0.1f);     /* crosses 0.5 */
  CHECK(ctx.output[0].t.x == doctest::Approx(5.0f)); /* switched to B */
}

TEST_CASE("SM: Any-State trigger fires once and auto-resets") {
  anim::AnimGraphAsset a;
  a.variables.push_back({"hit", anim::VarType::Trigger, glm::vec4(0.0f)});
  a.nodes.resize(4);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Idle";
  a.nodes[1].kind = anim::NodeKind::ClipSampler;
  a.nodes[1].clip = "Hit";
  a.nodes[2].kind = anim::NodeKind::StateMachine;
  a.nodes[2].inputs = {0, 1};
  a.nodes[2].states.emplace_back("Idle");
  a.nodes[2].states.emplace_back("Hit");
  anim::TransitionDesc t;
  t.from = anim::TransitionDesc::kAnyState;
  t.to = 1;
  t.duration = 0.0f;
  t.conditions = {{"hit", anim::Compare::TriggerSet, 0.0f}};
  a.nodes[2].transitions = {t};
  a.nodes[3].kind = anim::NodeKind::Result;
  a.nodes[3].inputs = {2};
  a.result_node = 3;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const std::vector<assets::AnimationClip> clips = {ConstClip("Idle", 0.0f),
                                                    ConstClip("Hit", 9.0f)};

  anim::Evaluate(def, ctx, skel, clips, 0.1f);
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f)); /* Idle */

  ctx.SetTrigger("hit");
  anim::Evaluate(def, ctx, skel, clips, 0.1f);
  CHECK(ctx.output[0].t.x == doctest::Approx(9.0f));               /* fired -> Hit */
  CHECK(ctx.triggers[static_cast<u32>(ctx.VarIndex("hit"))] == 0); /* one-shot reset */
}

TEST_CASE("SM: inertialized transition eases from source toward target") {
  auto compiled = anim::Compile(TwoStateSM(anim::TransitionMode::Inertialize, 0.3f));
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const std::vector<assets::AnimationClip> clips = {ConstClip("Idle", 0.0f),
                                                    ConstClip("Run", 2.0f)};

  ctx.SetFloat("speed", 0.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.1f); /* build 2 frames of history */
  anim::Evaluate(def, ctx, skel, clips, 0.1f);

  ctx.SetFloat("speed", 1.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.1f); /* transition begins, partway through ease */
  CHECK(ctx.output[0].t.x > 0.0f);
  CHECK(ctx.output[0].t.x < 2.0f);

  for (int i = 0; i < 4; ++i)
    anim::Evaluate(def, ctx, skel, clips, 0.1f); /* > 0.3s elapsed */
  CHECK(ctx.output[0].t.x == doctest::Approx(2.0f));
}

TEST_CASE("SM: inactive state branches are not evaluated (frozen phase)") {
  auto compiled = anim::Compile(TwoStateSM(anim::TransitionMode::CrossFade, 0.2f));
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const std::vector<assets::AnimationClip> clips = {ConstClip("Idle", 0.0f),
                                                    ConstClip("Run", 2.0f)};

  ctx.SetFloat("speed", 0.0f); /* stay in Idle */
  for (int i = 0; i < 5; ++i)
    anim::Evaluate(def, ctx, skel, clips, 0.1f);

  int idle_idx = -1, run_idx = -1;
  for (u32 i = 0; i < def.nodes.size(); ++i) {
    if (def.nodes[i].kind != anim::NodeKind::ClipSampler)
      continue;
    if (def.nodes[i].clip == "Idle")
      idle_idx = static_cast<int>(i);
    if (def.nodes[i].clip == "Run")
      run_idx = static_cast<int>(i);
  }
  REQUIRE(idle_idx >= 0);
  REQUIRE(run_idx >= 0);
  CHECK(ctx.node_state[static_cast<u32>(idle_idx)].phase > 0.0f); /* active -> advanced */
  CHECK(ctx.node_state[static_cast<u32>(run_idx)].phase == doctest::Approx(0.0f)); /* culled */
}

TEST_CASE("SM: nested sub-state-machine is inlined and drives its own transitions") {
  /* Sub-SM: SubIdle(x=3) -> SubRun(x=4) when "subspeed" > 0.1. */
  anim::AnimGraphAsset sub;
  sub.variables.push_back({"subspeed", anim::VarType::Float, glm::vec4(0.0f)});
  sub.nodes.resize(4);
  sub.nodes[0].kind = anim::NodeKind::ClipSampler;
  sub.nodes[0].clip = "SubIdle";
  sub.nodes[1].kind = anim::NodeKind::ClipSampler;
  sub.nodes[1].clip = "SubRun";
  sub.nodes[2].kind = anim::NodeKind::StateMachine;
  sub.nodes[2].inputs = {0, 1};
  sub.nodes[2].states.emplace_back("SubIdle");
  sub.nodes[2].states.emplace_back("SubRun");
  {
    anim::TransitionDesc t;
    t.from = 0;
    t.to = 1;
    t.duration = 0.0f;
    t.conditions = {{"subspeed", anim::Compare::Greater, 0.1f}};
    sub.nodes[2].transitions = {t};
  }
  sub.nodes[3].kind = anim::NodeKind::Result;
  sub.nodes[3].inputs = {2};
  sub.result_node = 3;

  /* Parent SM: Simple(Idle x=0) -> Nested(the sub-SM) when "enter" trigger
   * fires. */
  anim::AnimGraphAsset a;
  a.variables.push_back({"enter", anim::VarType::Trigger, glm::vec4(0.0f)});
  a.nodes.resize(3);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Idle";
  a.nodes[1].kind = anim::NodeKind::StateMachine;
  a.nodes[1].inputs = {0}; /* state 0 content = Idle; state 1's content comes from the sub-SM */
  a.nodes[1].states.emplace_back("Simple");
  a.nodes[1].states.emplace_back("Nested");
  a.sub_graphs.push_back(std::move(sub));
  a.nodes[1].states[1].sub_graph_index = static_cast<u32>(a.sub_graphs.size() - 1u);
  {
    anim::TransitionDesc t;
    t.from = 0;
    t.to = 1;
    t.duration = 0.0f;
    t.conditions = {{"enter", anim::Compare::TriggerSet, 0.0f}};
    a.nodes[1].transitions = {t};
  }
  a.nodes[2].kind = anim::NodeKind::Result;
  a.nodes[2].inputs = {1};
  a.result_node = 2;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  CHECK(def.nodes.size() == 7);        /* 3 parent + 4 inlined sub nodes */
  CHECK(ctx_has_var(def, "subspeed")); /* the sub-SM's variable was merged in */

  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  const std::vector<assets::AnimationClip> clips = {
      ConstClip("Idle", 0.0f), ConstClip("SubIdle", 3.0f), ConstClip("SubRun", 4.0f)};

  /* Parent starts in Simple = Idle. */
  anim::Evaluate(def, ctx, skel, clips, 0.1f);
  CHECK(ctx.output[0].t.x == doctest::Approx(0.0f));

  /* Enter the nested SM: parent -> Nested, the sub-SM starts in SubIdle (x=3).
   */
  ctx.SetTrigger("enter");
  anim::Evaluate(def, ctx, skel, clips, 0.1f);
  CHECK(ctx.output[0].t.x == doctest::Approx(3.0f));

  /* Drive the sub-SM's own transition: SubIdle -> SubRun (x=4). */
  ctx.SetFloat("subspeed", 1.0f);
  anim::Evaluate(def, ctx, skel, clips, 0.1f);
  CHECK(ctx.output[0].t.x == doctest::Approx(4.0f));
}

TEST_CASE("SM: sync group shares one phase advanced by the leader") {
  anim::AnimGraphAsset a;
  a.nodes.resize(4);
  a.nodes[0].kind = anim::NodeKind::ClipSampler;
  a.nodes[0].clip = "Walk";
  a.nodes[0].sync_group = "g";
  a.nodes[1].kind = anim::NodeKind::ClipSampler;
  a.nodes[1].clip = "Run";
  a.nodes[1].sync_group = "g";
  a.nodes[2].kind = anim::NodeKind::Blend;
  a.nodes[2].inputs = {0, 1};
  a.nodes[3].kind = anim::NodeKind::Result;
  a.nodes[3].inputs = {2};
  a.result_node = 3;

  auto compiled = anim::Compile(a);
  REQUIRE(compiled.has_value());
  anim::AnimGraphDef def = std::move(*compiled);
  anim::AnimGraphContext ctx;
  ctx.Init(def);
  const auto skel = OneJoint();
  /* Different durations: only the leader (Walk, dur 1) advances the shared
   * phase. */
  const std::vector<assets::AnimationClip> clips = {ConstClip("Walk", 0.0f, 1.0f),
                                                    ConstClip("Run", 1.0f, 0.5f)};

  anim::Evaluate(def, ctx, skel, clips, 0.1f);
  CHECK(ctx.sync_phase["g"] == doctest::Approx(0.1f)); /* advanced once, by Walk's duration */
  anim::Evaluate(def, ctx, skel, clips, 0.1f);
  CHECK(ctx.sync_phase["g"] == doctest::Approx(0.2f));
}
