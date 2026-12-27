#include <doctest.h>

#include <mosaic/ecs/resource_context.hpp>

#include <atomic>
#include <thread>
#include <utility>

using namespace mosaic;
using ecs::ResourceContext;

/* The generic runtime resource/capability mechanism. Owned registrations live
   and die with their module tag; borrowed registrations are caller-owned
   pointers. */

namespace {

struct OwnedValue {
  int payload = 0;
  bool *destroyed = nullptr;

  explicit OwnedValue(int p, bool *d = nullptr) : payload(p), destroyed(d) {}
  ~OwnedValue() {
    if (destroyed)
      *destroyed = true;
  }
};

struct EngineValue {};

} /* namespace */

TEST_CASE("ResourceContext: owned registration is destroyed by RemoveModule") {
  ResourceContext ctx;
  bool destroyed = false;

  {
    auto &v = ctx.Add<OwnedValue>(7u, 42, &destroyed);
    CHECK(v.payload == 42);
  }

  ctx.RemoveModule(7u);
  CHECK(destroyed);
  CHECK(ctx.TryGet<OwnedValue>() == nullptr);
}

TEST_CASE("ResourceContext: RemoveModule clears only matching tags") {
  ResourceContext ctx;

  ctx.Add<OwnedValue>(3u, 1);
  ctx.Add<EngineValue>(0u);

  ctx.RemoveModule(3u);
  CHECK(ctx.TryGet<OwnedValue>() == nullptr);  /* module-owned, removed   */
  CHECK(ctx.TryGet<EngineValue>() != nullptr); /* engine-owned, survives  */
  ctx.Clear();
}

TEST_CASE("ResourceContext: engine tag survives RemoveModule") {
  ResourceContext ctx;
  ctx.Add<OwnedValue>(0u, 5);
  ctx.RemoveModule(3u);
  CHECK(ctx.TryGet<OwnedValue>() != nullptr);
  ctx.Clear();
  CHECK(ctx.TryGet<OwnedValue>() == nullptr);
}

TEST_CASE("ResourceContext: borrowed Set replaces owned and is not destroyed") {
  ResourceContext ctx;
  bool destroyed = false;

  ctx.Add<OwnedValue>(1u, 1, &destroyed);

  OwnedValue borrowed(9);
  ctx.Set<OwnedValue>(&borrowed, 1u);

  CHECK(destroyed); /* owned instance dropped on replace */
  CHECK(ctx.TryGet<OwnedValue>() == &borrowed);
  ctx.RemoveModule(1u); /* borrowed slot erased, borrowed object untouched */
  CHECK(borrowed.payload == 9);
  CHECK(ctx.TryGet<OwnedValue>() == nullptr);
}

TEST_CASE("ResourceContext: Get checks and Remove erases") {
  ResourceContext ctx;
  ctx.Add<OwnedValue>(0u, 3);
  CHECK(ctx.Get<OwnedValue>().payload == 3);
  ctx.Remove<OwnedValue>();
  CHECK(ctx.TryGet<OwnedValue>() == nullptr);
  ctx.Clear();
}

namespace {
template <int N> struct Numbered {};
template <int... Ns> void AddNumbered(ResourceContext &ctx, std::integer_sequence<int, Ns...>) {
  (ctx.Add<Numbered<Ns>>(7u), ...);
}
} /* namespace */

/* A data race shows under ThreadSanitizer (linux-clang-tsan). */
TEST_CASE("ResourceContext: lookups run alongside registration of other types") {
  ResourceContext ctx;
  EngineValue engine;
  ctx.Set(&engine);
  std::atomic<bool> done{false};
  u32 misses = 0u;
  std::thread reader([&] {
    do {
      misses += ctx.TryGet<EngineValue>() != &engine;
    } while (!done.load(std::memory_order_relaxed));
  });
  AddNumbered(ctx, std::make_integer_sequence<int, 200>{});
  done = true;
  reader.join();
  CHECK(misses == 0u);
}

TEST_CASE("ResourceContext: Clear nulls slots before destructors and allows re-entrant Remove") {
  struct PeerResource {
    int magic = 1234;
  };
  struct ReentrantResource {
    ResourceContext *ctx = nullptr;
    bool *saw_null_peer = nullptr;
    bool *removed_without_deadlock = nullptr;

    ~ReentrantResource() {
      if (ctx) {
        if (saw_null_peer)
          *saw_null_peer = (ctx->TryGet<PeerResource>() == nullptr);
        ctx->Remove<PeerResource>();
        if (removed_without_deadlock)
          *removed_without_deadlock = true;
      }
    }
  };

  /* Case 1: Clear() nulls slots before invoking destructors and unlocks mutex_. */
  {
    ResourceContext ctx;
    bool saw_null_peer = false;
    bool removed_ok = false;
    ctx.Add<PeerResource>(0u);
    ctx.Add<ReentrantResource>(0u, &ctx, &saw_null_peer, &removed_ok);
    ctx.Clear();
    CHECK(saw_null_peer);
    CHECK(removed_ok);
  }

  /* Case 2: Remove<T>() invokes deleter outside mutex_, allowing re-entrant Remove<U>(). */
  {
    ResourceContext ctx;
    bool saw_null_peer = false;
    bool removed_ok = false;
    ctx.Add<PeerResource>(0u);
    ctx.Add<ReentrantResource>(0u, &ctx, &saw_null_peer, &removed_ok);
    ctx.Remove<ReentrantResource>();
    CHECK_FALSE(saw_null_peer);
    CHECK(removed_ok);
    CHECK(ctx.TryGet<PeerResource>() == nullptr);
  }
}
