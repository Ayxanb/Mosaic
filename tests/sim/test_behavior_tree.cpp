#include <doctest.h>

#include <mosaic/ai/behavior_tree.hpp>

using namespace mosaic;
using mosaic::ai::BehaviorTree;
using mosaic::ai::BehaviorTreeBuilder;
using mosaic::ai::Blackboard;
using mosaic::ai::BtContext;
using mosaic::ai::BtStatus;

namespace {

/* A leaf that returns a fixed status and counts how many times it ran. */
struct Counter {
  int *runs;
  BtStatus result;
  BtStatus operator()(BtContext &) const {
    ++*runs;
    return result;
  }
};

BtContext MakeCtx(Blackboard &bb) {
  BtContext c;
  c.blackboard = &bb;
  return c;
}

} /* namespace */

TEST_CASE("Blackboard stores and retrieves typed values") {
  Blackboard bb;
  CHECK_FALSE(bb.Has("hp"));

  bb.Set<f32>("hp", 42.0f);
  bb.Set<bool>("alert", true);
  bb.Set<i32>("ammo", 5);

  CHECK(bb.Has("hp"));
  CHECK(bb.Get<f32>("hp") == doctest::Approx(42.0f));
  CHECK(bb.Get<bool>("alert") == true);
  CHECK(bb.Get<i32>("ammo") == 5);

  /* missing key falls back */
  CHECK(bb.Get<f32>("missing", -1.0f) == doctest::Approx(-1.0f));
  REQUIRE(bb.Values().size() == 3u);
  CHECK(std::get<i32>(bb.Values().at("ammo")) == 5);
  bb.Set<f32>("ammo", 0.5f);
  CHECK(bb.Values().size() == 3u);
  CHECK(bb.Get<f32>("ammo") == 0.5f);

  /* wrong type falls back rather than reinterpreting */
  CHECK(bb.Get<i32>("hp", -7) == -7);

  bb.Clear();
  CHECK_FALSE(bb.Has("hp"));
}

TEST_CASE("Sequence semantics") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);

  SUBCASE("all success -> success, all run once") {
    int a = 0, b = 0;
    BehaviorTree t = BehaviorTreeBuilder()
                         .Sequence()
                         .Action(Counter{&a, BtStatus::Success})
                         .Action(Counter{&b, BtStatus::Success})
                         .End()
                         .Build();
    CHECK(t.Tick(ctx) == BtStatus::Success);
    CHECK(a == 1);
    CHECK(b == 1);
  }

  SUBCASE("first failure short-circuits") {
    int a = 0, b = 0;
    BehaviorTree t = BehaviorTreeBuilder()
                         .Sequence()
                         .Action(Counter{&a, BtStatus::Failure})
                         .Action(Counter{&b, BtStatus::Success})
                         .End()
                         .Build();
    CHECK(t.Tick(ctx) == BtStatus::Failure);
    CHECK(a == 1);
    CHECK(b == 0);
  }

  SUBCASE("running short-circuits") {
    int a = 0, b = 0;
    BehaviorTree t = BehaviorTreeBuilder()
                         .Sequence()
                         .Action(Counter{&a, BtStatus::Running})
                         .Action(Counter{&b, BtStatus::Success})
                         .End()
                         .Build();
    CHECK(t.Tick(ctx) == BtStatus::Running);
    CHECK(b == 0);
  }
}

TEST_CASE("Selector semantics") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);

  SUBCASE("first success short-circuits") {
    int a = 0, b = 0;
    BehaviorTree t = BehaviorTreeBuilder()
                         .Selector()
                         .Action(Counter{&a, BtStatus::Success})
                         .Action(Counter{&b, BtStatus::Success})
                         .End()
                         .Build();
    CHECK(t.Tick(ctx) == BtStatus::Success);
    CHECK(a == 1);
    CHECK(b == 0);
  }

  SUBCASE("all failure -> failure") {
    int a = 0, b = 0;
    BehaviorTree t = BehaviorTreeBuilder()
                         .Selector()
                         .Action(Counter{&a, BtStatus::Failure})
                         .Action(Counter{&b, BtStatus::Failure})
                         .End()
                         .Build();
    CHECK(t.Tick(ctx) == BtStatus::Failure);
    CHECK(a == 1);
    CHECK(b == 1);
  }
}

TEST_CASE("Decorators") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);
  int n = 0;

  SUBCASE("Inverter swaps success/failure") {
    BehaviorTree t =
        BehaviorTreeBuilder().Inverter().Action(Counter{&n, BtStatus::Success}).End().Build();
    CHECK(t.Tick(ctx) == BtStatus::Failure);
  }

  SUBCASE("Succeeder maps failure to success") {
    BehaviorTree t =
        BehaviorTreeBuilder().Succeeder().Action(Counter{&n, BtStatus::Failure}).End().Build();
    CHECK(t.Tick(ctx) == BtStatus::Success);
  }

  SUBCASE("Repeater keeps running and re-ticks its child") {
    BehaviorTree t =
        BehaviorTreeBuilder().Repeater().Action(Counter{&n, BtStatus::Success}).End().Build();
    CHECK(t.Tick(ctx) == BtStatus::Running);
    CHECK(t.Tick(ctx) == BtStatus::Running);
    CHECK(n == 2);
  }
}

TEST_CASE("Parallel fails fast, else aggregates") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);
  int a = 0, b = 0;

  SUBCASE("any failure -> failure") {
    BehaviorTree t = BehaviorTreeBuilder()
                         .Parallel()
                         .Action(Counter{&a, BtStatus::Success})
                         .Action(Counter{&b, BtStatus::Failure})
                         .End()
                         .Build();
    CHECK(t.Tick(ctx) == BtStatus::Failure);
  }

  SUBCASE("any running, none failed -> running") {
    BehaviorTree t = BehaviorTreeBuilder()
                         .Parallel()
                         .Action(Counter{&a, BtStatus::Success})
                         .Action(Counter{&b, BtStatus::Running})
                         .End()
                         .Build();
    CHECK(t.Tick(ctx) == BtStatus::Running);
  }
}

TEST_CASE("Condition reads the blackboard and drives a nested tree") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);
  int chased = 0;

  BehaviorTree t = BehaviorTreeBuilder()
                       .Selector()
                       .Sequence()
                       .Condition([](BtContext &c) { return c.blackboard->Get<bool>("see"); })
                       .Action(Counter{&chased, BtStatus::Success})
                       .End()
                       .Action([](BtContext &) { return BtStatus::Success; })
                       .End()
                       .Build();

  /* no target: the condition fails, the sequence fails, patrol runs */
  CHECK(t.Tick(ctx) == BtStatus::Success);
  CHECK(chased == 0);

  /* target seen: condition passes, chase action runs */
  bb.Set<bool>("see", true);
  CHECK(t.Tick(ctx) == BtStatus::Success);
  CHECK(chased == 1);
}

TEST_CASE("Empty tree fails safely") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);
  BehaviorTree t;
  CHECK(t.Tick(ctx) == BtStatus::Failure);
}

TEST_CASE("Parallel invokes OnAbort on running sibling when another child fails") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);
  int aborted = 0;

  BehaviorTree t = BehaviorTreeBuilder()
                       .Parallel()
                       .Action([](BtContext &) { return BtStatus::Running; })
                       .OnAbort([&](BtContext &) { ++aborted; })
                       .Action([](BtContext &) { return BtStatus::Failure; })
                       .End()
                       .Build();

  CHECK(t.Tick(ctx) == BtStatus::Failure);
  CHECK(aborted == 1);
}

TEST_CASE("Parallel records its running children and aborts those it no longer reaches") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);
  BtStatus first = BtStatus::Success;
  int aborted = 0;

  BehaviorTree t = BehaviorTreeBuilder()
                       .Parallel()
                       .Name("both")
                       .Action([&](BtContext &) { return first; })
                       .Name("watch")
                       .Action([](BtContext &) { return BtStatus::Running; })
                       .OnAbort([&](BtContext &) { ++aborted; })
                       .End()
                       .Build();
  CHECK(t.nodes[0].name == "both");
  CHECK(t.nodes[1].name == "watch");
  CHECK(t.nodes[2].name.empty());

  CHECK(t.Tick(ctx) == BtStatus::Running);
  CHECK_FALSE(bb.IsChildRunning(1u));
  CHECK(bb.IsChildRunning(2u));

  /* The second child is not ticked any more, but it runs since the tick before. */
  first = BtStatus::Failure;
  CHECK(t.Tick(ctx) == BtStatus::Failure);
  CHECK(aborted == 1);
  CHECK_FALSE(bb.IsChildRunning(2u));
  CHECK(t.Tick(ctx) == BtStatus::Failure);
  CHECK(aborted == 1);

  first = BtStatus::Running;
  CHECK(t.Tick(ctx) == BtStatus::Running);
  CHECK(bb.IsChildRunning(1u));
  t.Abort(ctx);
  CHECK(aborted == 2);
  CHECK_FALSE(bb.IsChildRunning(1u));
  CHECK_FALSE(bb.IsChildRunning(2u));
}

TEST_CASE("Sequence and Selector do not abort children that completed normally") {
  Blackboard bb;
  BtContext ctx = MakeCtx(bb);
  BtStatus seq_first = BtStatus::Running;
  int seq_aborted = 0;
  BehaviorTree seq = BehaviorTreeBuilder()
                         .Sequence()
                         .Action([&](BtContext &) { return seq_first; })
                         .OnAbort([&](BtContext &) { ++seq_aborted; })
                         .Action([](BtContext &) { return BtStatus::Running; })
                         .End()
                         .Build();
  CHECK(seq.Tick(ctx) == BtStatus::Running);
  seq_first = BtStatus::Success;
  CHECK(seq.Tick(ctx) == BtStatus::Running);
  CHECK(seq_aborted == 0);

  Blackboard bb2;
  BtContext ctx2 = MakeCtx(bb2);
  BtStatus sel_first = BtStatus::Running;
  int sel_aborted = 0;
  BehaviorTree sel = BehaviorTreeBuilder()
                         .Selector()
                         .Action([&](BtContext &) { return sel_first; })
                         .OnAbort([&](BtContext &) { ++sel_aborted; })
                         .Action([](BtContext &) { return BtStatus::Running; })
                         .End()
                         .Build();
  CHECK(sel.Tick(ctx2) == BtStatus::Running);
  sel_first = BtStatus::Failure;
  CHECK(sel.Tick(ctx2) == BtStatus::Running);
  CHECK(sel_aborted == 0);
}
