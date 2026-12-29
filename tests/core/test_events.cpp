#include <doctest.h>

#include <mosaic/platform/events.hpp>

#include <memory>
#include <vector>

using namespace mosaic;

namespace {

struct TestDispatchEvent {
  u32 value = 0u;
};

struct HeapListener {
  u32 sentinel = 0xCAFEBABEu;
  u32 hits = 0u;
};

} /* namespace */

TEST_CASE("events::Dispatch skips listeners unregistered and destroyed re-entrantly") {
  events::Initialize();

  auto victim = std::make_unique<HeapListener>();
  HeapListener *victim_ptr = victim.get();
  u32 destroyer_hits = 0u;
  u32 survivor_hits = 0u;
  u32 victim_hits = 0u;
  int destroyer_owner = 0;
  int survivor_owner = 0;

  REQUIRE(
      events::Register<TestDispatchEvent>(&destroyer_owner, [&](const TestDispatchEvent &) -> bool {
        ++destroyer_hits;
        if (victim != nullptr) {
          CHECK(events::Unregister<TestDispatchEvent>(victim_ptr));
          victim.reset();
        }
        return false;
      }));

  REQUIRE(events::Register<TestDispatchEvent>(
      victim_ptr, [victim_ptr, &victim_hits](const TestDispatchEvent &ev) -> bool {
        /* Dereferencing victim_ptr here would trigger ASan heap-use-after-free
         * if Dispatch invoked an unregistered listener. */
        if (victim_ptr->sentinel == 0xCAFEBABEu) {
          victim_ptr->hits += ev.value;
        }
        ++victim_hits;
        return false;
      }));

  REQUIRE(
      events::Register<TestDispatchEvent>(&survivor_owner, [&](const TestDispatchEvent &) -> bool {
        ++survivor_hits;
        return false;
      }));

  events::Dispatch(TestDispatchEvent{7u});

  CHECK(destroyer_hits == 1u);
  CHECK(victim_hits == 0u);
  CHECK(victim == nullptr);
  CHECK(survivor_hits == 1u);

  events::UnregisterAll(&destroyer_owner);
  events::UnregisterAll(&survivor_owner);
  events::Shutdown();
}

TEST_CASE(
    "events::Dispatch skips listeners removed via UnregisterAll and ignores same-address reuse") {
  events::Initialize();

  int owner_a = 0;
  int reused_owner = 0;
  u32 old_hits = 0u;
  u32 new_hits = 0u;

  REQUIRE(events::Register<TestDispatchEvent>(&owner_a, [&](const TestDispatchEvent &) -> bool {
    events::UnregisterAll(&reused_owner);
    /* Re-register a brand new handler under the exact same owner pointer. */
    CHECK(
        events::Register<TestDispatchEvent>(&reused_owner, [&](const TestDispatchEvent &) -> bool {
          ++new_hits;
          return false;
        }));
    return false;
  }));

  REQUIRE(
      events::Register<TestDispatchEvent>(&reused_owner, [&](const TestDispatchEvent &) -> bool {
        ++old_hits;
        return false;
      }));

  /* First dispatch must invoke neither the removed old handler nor the newly added one. */
  events::Dispatch(TestDispatchEvent{1u});
  CHECK(old_hits == 0u);
  CHECK(new_hits == 0u);

  /* Unregister owner_a so the second dispatch invokes the replacement registration cleanly. */
  CHECK(events::Unregister<TestDispatchEvent>(&owner_a));
  events::Dispatch(TestDispatchEvent{2u});
  CHECK(old_hits == 0u);
  CHECK(new_hits == 1u);

  events::UnregisterAll(&reused_owner);
  events::Shutdown();
}

TEST_CASE("events::Dispatch handles >32 listeners with re-entrant unregistration") {
  events::Initialize();

  constexpr u32 kCount = 48u;
  std::vector<std::unique_ptr<HeapListener>> listeners;
  listeners.reserve(kCount);
  for (u32 i = 0u; i < kCount; ++i) {
    listeners.push_back(std::make_unique<HeapListener>());
  }

  int controller = 0;
  u32 removed_hits = 0u;
  u32 kept_hits = 0u;

  REQUIRE(events::Register<TestDispatchEvent>(&controller, [&](const TestDispatchEvent &) -> bool {
    for (u32 i = 0u; i < kCount; i += 2u) {
      if (listeners[i] != nullptr) {
        CHECK(events::Unregister<TestDispatchEvent>(listeners[i].get()));
        listeners[i].reset();
      }
    }
    return false;
  }));

  for (u32 i = 0u; i < kCount; ++i) {
    HeapListener *ptr = listeners[i].get();
    const bool is_even = (i % 2u) == 0u;
    REQUIRE(events::Register<TestDispatchEvent>(
        ptr, [ptr, is_even, &removed_hits, &kept_hits](const TestDispatchEvent &) -> bool {
          if (ptr->sentinel == 0xCAFEBABEu) {
            ++ptr->hits;
          }
          if (is_even) {
            ++removed_hits;
          } else {
            ++kept_hits;
          }
          return false;
        }));
  }

  events::Dispatch(TestDispatchEvent{3u});

  CHECK(removed_hits == 0u);
  CHECK(kept_hits == kCount / 2u);

  events::Shutdown();
}
