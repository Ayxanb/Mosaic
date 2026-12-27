#include <doctest.h>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/detail/bitset.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world.hpp>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace mosaic;

TEST_CASE("DynamicBitset: inline SBO and heap promotion behave identically") {
  ecs::detail::DynamicBitset a;
  ecs::detail::DynamicBitset b;

  CHECK(a.IsInline());
  CHECK_FALSE(a.Any());

  a.Set(3u);
  a.Set(255u);
  CHECK(a.IsInline());
  CHECK(a.Test(3u));
  CHECK(a.Test(255u));
  CHECK_FALSE(a.Test(256u));

  b.Set(255u);
  CHECK(a.Intersects(b));
  b.ClearBit(255u);
  CHECK_FALSE(a.Intersects(b));

  /* Promote past 256 bits (synthetic high component IDs). */
  b.Set(1500u);
  CHECK_FALSE(b.IsInline());
  CHECK(b.Test(1500u));
  CHECK_FALSE(a.Intersects(b));

  a.OrWith(b);
  CHECK_FALSE(a.IsInline());
  CHECK(a.Test(3u));
  CHECK(a.Test(255u));
  CHECK(a.Test(1500u));
  CHECK(a.Intersects(b));
  CHECK(a.Count() == 3u);
}

TEST_CASE("DAG Scheduler: barrier-free execution lets fast chain finish before "
          "slow sibling") {
  REQUIRE(jobsystem::Initialize(4));
  ecs::World world;
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemScheduler sched;

  std::atomic<bool> fast_chain_done{false};
  std::atomic<bool> slow_saw_chain_done{false};

  struct SlowSibling final : ecs::System {
    std::atomic<bool> &fast_done;
    std::atomic<bool> &saw_done;
    SlowSibling(std::atomic<bool> &fd, std::atomic<bool> &sd) : fast_done(fd), saw_done(sd) {}
    ecs::SystemDescription Describe() const override {
      return {.name = "SlowSibling", .phase = ecs::SystemPhase::Update, .writes = {2001u}};
    }
    void Execute(ecs::SystemContext &) override {
      /* Wait up to 200ms for the independent 3-step fast chain to finish
         concurrently. Under old layer barriers, FastB could NEVER start until
         SlowSibling exited, so this spin would always time out! */
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
      while (!fast_done.load(std::memory_order_acquire) &&
             std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
      }
      saw_done.store(fast_done.load(std::memory_order_acquire), std::memory_order_release);
    }
  };

  struct ChainStep final : ecs::System {
    std::string name;
    std::vector<ecs::ComponentId> reads;
    std::vector<ecs::ComponentId> writes;
    std::atomic<u32> &seq;
    u32 expected_seq;
    std::atomic<bool> *done_flag;

    ChainStep(std::string n, std::vector<ecs::ComponentId> r, std::vector<ecs::ComponentId> w,
              std::atomic<u32> &s, u32 exp, std::atomic<bool> *df = nullptr)
        : name(std::move(n)), reads(std::move(r)), writes(std::move(w)), seq(s), expected_seq(exp),
          done_flag(df) {}

    ecs::SystemDescription Describe() const override {
      return {.name = name, .phase = ecs::SystemPhase::Update, .reads = reads, .writes = writes};
    }
    void Execute(ecs::SystemContext &) override {
      const u32 got = seq.fetch_add(1u, std::memory_order_acq_rel);
      CHECK(got == expected_seq);
      if (done_flag)
        done_flag->store(true, std::memory_order_release);
    }
  };

  std::atomic<u32> seq{0u};
  REQUIRE(sched.Register(std::make_unique<SlowSibling>(fast_chain_done, slow_saw_chain_done))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<ChainStep>("FastA", std::vector<ecs::ComponentId>{},
                                                    std::vector<ecs::ComponentId>{2010u}, seq, 0u))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<ChainStep>("FastB", std::vector<ecs::ComponentId>{2010u},
                                                    std::vector<ecs::ComponentId>{2011u}, seq, 1u))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<ChainStep>("FastC", std::vector<ecs::ComponentId>{2011u},
                                                    std::vector<ecs::ComponentId>{2012u}, seq, 2u,
                                                    &fast_chain_done))
              .has_value());
  REQUIRE(sched.Build().has_value());
  CHECK(sched.EdgeCount(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update) >= 2u);

  ecs::SystemContext ctx{.world = &world, .commands = commands, .resources = resources};
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());

  CHECK(seq.load() == 3u);
  CHECK(fast_chain_done.load());
  CHECK(slow_saw_chain_done.load());
}

TEST_CASE("DAG Scheduler: main_thread_only pins execution to calling thread "
          "across dependencies") {
  REQUIRE(jobsystem::Initialize(4));
  ecs::World world;
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemScheduler sched;

  const std::thread::id caller_tid = std::this_thread::get_id();
  std::atomic<u32> step{0u};
  std::atomic<bool> main_pre_ok{false};
  std::atomic<bool> main_post_ok{false};

  struct StepSys final : ecs::System {
    std::string name;
    std::vector<ecs::ComponentId> reads;
    std::vector<ecs::ComponentId> writes;
    bool main_only;
    std::thread::id expected_tid;
    std::atomic<u32> &step;
    u32 expected_step;
    std::atomic<bool> *tid_ok;

    StepSys(std::string n, std::vector<ecs::ComponentId> r, std::vector<ecs::ComponentId> w, bool m,
            std::thread::id tid, std::atomic<u32> &s, u32 es, std::atomic<bool> *ok)
        : name(std::move(n)), reads(std::move(r)), writes(std::move(w)), main_only(m),
          expected_tid(tid), step(s), expected_step(es), tid_ok(ok) {}

    ecs::SystemDescription Describe() const override {
      return {.name = name,
              .phase = ecs::SystemPhase::Update,
              .reads = reads,
              .writes = writes,
              .main_thread_only = main_only};
    }
    void Execute(ecs::SystemContext &) override {
      CHECK(step.fetch_add(1u, std::memory_order_acq_rel) == expected_step);
      if (tid_ok)
        tid_ok->store(std::this_thread::get_id() == expected_tid);
    }
  };

  /* MainPre (main) -> WorkerMid (any) -> MainPost (main). */
  REQUIRE(sched
              .Register(std::make_unique<StepSys>("MainPre", std::vector<ecs::ComponentId>{},
                                                  std::vector<ecs::ComponentId>{3001u}, true,
                                                  caller_tid, step, 0u, &main_pre_ok))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<StepSys>("WorkerMid", std::vector<ecs::ComponentId>{3001u},
                                                  std::vector<ecs::ComponentId>{3002u}, false,
                                                  caller_tid, step, 1u, nullptr))
              .has_value());
  REQUIRE(sched
              .Register(std::make_unique<StepSys>("MainPost", std::vector<ecs::ComponentId>{3002u},
                                                  std::vector<ecs::ComponentId>{3003u}, true,
                                                  caller_tid, step, 2u, &main_post_ok))
              .has_value());
  REQUIRE(sched.Build().has_value());

  ecs::SystemContext ctx{.world = &world, .commands = commands, .resources = resources};
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx).has_value());

  CHECK(step.load() == 3u);
  CHECK(main_pre_ok.load());
  CHECK(main_post_ok.load());
}

TEST_CASE("DAG Scheduler: ExecutionFilter skips middle node without stalling "
          "downstream nodes") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World world;
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemScheduler sched;

  std::atomic<u32> ran_a{0u};
  std::atomic<u32> ran_b{0u};
  std::atomic<u32> ran_c{0u};

  struct CounterSys final : ecs::System {
    std::string name;
    std::vector<ecs::ComponentId> r, w;
    std::atomic<u32> &hit;
    CounterSys(std::string n, std::vector<ecs::ComponentId> rr, std::vector<ecs::ComponentId> ww,
               std::atomic<u32> &h)
        : name(std::move(n)), r(std::move(rr)), w(std::move(ww)), hit(h) {}
    ecs::SystemDescription Describe() const override {
      return {.name = name, .phase = ecs::SystemPhase::Update, .reads = r, .writes = w};
    }
    void Execute(ecs::SystemContext &) override { hit.fetch_add(1u); }
  };

  /* A (mod 0) -> B (mod 9) -> C (mod 0). Filter excludes mod 9; A and C must
   * still run. */
  REQUIRE(sched
              .Register(std::make_unique<CounterSys>("FilterA", std::vector<ecs::ComponentId>{},
                                                     std::vector<ecs::ComponentId>{4001u}, ran_a),
                        0u)
              .has_value());
  REQUIRE(
      sched
          .Register(std::make_unique<CounterSys>("FilterB", std::vector<ecs::ComponentId>{4001u},
                                                 std::vector<ecs::ComponentId>{4002u}, ran_b),
                    9u)
          .has_value());
  REQUIRE(
      sched
          .Register(std::make_unique<CounterSys>("FilterC", std::vector<ecs::ComponentId>{4002u},
                                                 std::vector<ecs::ComponentId>{4003u}, ran_c),
                    0u)
          .has_value());
  REQUIRE(sched.Build().has_value());

  ecs::SystemContext ctx{.world = &world, .commands = commands, .resources = resources};
  ecs::ExecutionFilter only_engine{.active_modules = {0u}};
  REQUIRE(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx, only_engine)
              .has_value());

  CHECK(ran_a.load() == 1u);
  CHECK(ran_b.load() == 0u);
  CHECK(ran_c.load() == 1u);
}

#if defined(__cpp_exceptions)
TEST_CASE("DAG Scheduler: exception in a node drains safely and rethrows "
          "without deadlock") {
  REQUIRE(jobsystem::Initialize(2));
  ecs::World world;
  ecs::CommandBuffer commands;
  ecs::ResourceContext resources;
  ecs::SystemScheduler sched;

  std::atomic<bool> downstream_ran{false};

  struct ThrowSys final : ecs::System {
    ecs::SystemDescription Describe() const override {
      return {.name = "ThrowSys", .phase = ecs::SystemPhase::Update, .writes = {5001u}};
    }
    void Execute(ecs::SystemContext &) override { throw std::runtime_error("dag_boom"); }
  };

  struct AfterThrowSys final : ecs::System {
    std::atomic<bool> &ran;
    explicit AfterThrowSys(std::atomic<bool> &r) : ran(r) {}
    ecs::SystemDescription Describe() const override {
      return {.name = "AfterThrowSys", .phase = ecs::SystemPhase::Update, .reads = {5001u}};
    }
    void Execute(ecs::SystemContext &) override { ran.store(true); }
  };

  REQUIRE(sched.Register(std::make_unique<ThrowSys>()).has_value());
  REQUIRE(sched.Register(std::make_unique<AfterThrowSys>(downstream_ran)).has_value());
  REQUIRE(sched.Build().has_value());

  ecs::SystemContext ctx{.world = &world, .commands = commands, .resources = resources};
  CHECK_THROWS_WITH(sched.Run(ecs::SystemDomain::Simulation, ecs::SystemPhase::Update, ctx),
                    "dag_boom");
  CHECK_FALSE(downstream_ran.load());
}

#endif
