#include <doctest.h>

#include <mosaic/ecs/detail/entity_pool.hpp>

using namespace mosaic;
using ecs::Entity;
using ecs::EntityPool;

TEST_CASE("EntityRegistry: create assigns unique live entities") {
  EntityPool reg;
  Entity a = reg.Create();
  Entity b = reg.Create();

  CHECK(reg.IsValid(a));
  CHECK(reg.IsValid(b));
  CHECK(a.index != b.index);
  CHECK(reg.Count() == 2);
}

TEST_CASE("EntityRegistry: destroy invalidates the handle and recycles the slot") {
  EntityPool reg;
  Entity a = reg.Create();
  const u32 slot = a.index;

  reg.Destroy(a);
  CHECK(!reg.IsValid(a));
  CHECK(reg.Count() == 0);

  /* The freed slot is reused with a bumped version, so the stale handle still
   * compares invalid. */
  Entity b = reg.Create();
  CHECK(b.index == slot);
  CHECK(b.version == a.version + 1);
  CHECK(reg.IsValid(b));
  CHECK(!reg.IsValid(a));
}

TEST_CASE("EntityRegistry: double-destroy of a stale handle is a no-op") {
  EntityPool reg;
  Entity a = reg.Create();
  reg.Destroy(a);
  Entity b = reg.Create(); /* recycles a's slot */

  reg.Destroy(a); /* stale - must not free b's slot */
  CHECK(reg.IsValid(b));
  CHECK(reg.Count() == 1);
}

TEST_CASE("EntityRegistry: At resolves slot index to the live entity") {
  EntityPool reg;
  Entity a = reg.Create();
  Entity b = reg.Create();

  CHECK(reg.At(a.index) == a);
  CHECK(reg.At(b.index) == b);

  reg.Destroy(a);
  CHECK(reg.At(a.index) == ecs::InvalidEntity);
  CHECK(reg.At(b.index) == b);

  /* Out-of-range slot. */
  CHECK(reg.At(12345) == ecs::InvalidEntity);
}

TEST_CASE("EntityRegistry: dense alive list stays consistent across removals") {
  EntityPool reg;
  Entity e[5];
  for (Entity &x : e)
    x = reg.Create();

  reg.Destroy(e[1]);
  reg.Destroy(e[3]);
  CHECK(reg.Count() == 3);

  /* Every listed entity is valid and none of the destroyed ones appear. */
  for (Entity live : reg.Entities()) {
    CHECK(reg.IsValid(live));
    CHECK(live != e[1]);
    CHECK(live != e[3]);
  }
}
