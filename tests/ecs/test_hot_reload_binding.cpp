/* The host-side pieces of module hot reload that need no shared library. */

#include <doctest.h>

#include <string>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/platform/shared_library.hpp>
#include <mosaic/serialize/hot_reload_binding.hpp>
#include <mosaic/serialize/type_registry.hpp>

using namespace mosaic;

namespace {

struct RebindArch {
  std::string text;
};
struct RebindSparse {
  static constexpr ecs::StorageMode kStorageMode = ecs::StorageMode::Sparse;
  std::string text;
};

void CountHook(ecs::World &, ecs::Entity, void *count) { ++*static_cast<int *>(count); }

} /* namespace */

TEST_CASE("WorldAccess::Rebind keeps archetype and sparse values") {
  ecs::World world;
  const ecs::Entity entity = world.Create();
  world.Add<RebindArch>(entity).text = "a string long enough to live on the heap, archetype";
  world.Add<RebindSparse>(entity).text = "a string long enough to live on the heap, sparse";

  bool arch_listed = false;
  bool sparse_listed = false;
  for (const ecs::detail::StorageOwner &owner : ecs::detail::WorldAccess::StorageOwners(world)) {
    REQUIRE(owner.code != nullptr);
    arch_listed |= owner.id == ecs::ComponentIdFor<RebindArch>() && owner.count == 1u;
    sparse_listed |= owner.id == ecs::ComponentIdFor<RebindSparse>() && owner.count == 1u;
  }
  CHECK(arch_listed);
  CHECK(sparse_listed);

  ecs::detail::WorldAccess::Rebind(world, ecs::World::DescribeDefaultComponent<RebindArch>());
  ecs::detail::WorldAccess::Rebind(world, ecs::World::DescribeDefaultComponent<RebindSparse>());
  CHECK(world.Get<RebindArch>(entity).text.ends_with("archetype"));
  CHECK(world.Get<RebindSparse>(entity).text.ends_with("sparse"));
  world.Destroy(entity);
  CHECK(world.ComponentCount<RebindSparse>() == 0u);
}

TEST_CASE("WorldAccess::RemoveHooksIf removes only the selected hooks") {
  ecs::World world;
  int added = 0;
  world.RegisterOnComponentAdded<RebindArch>(&CountHook, &added);
  ecs::detail::WorldAccess::RemoveHooksIf(
      world, [](const void *, void *) { return false; }, nullptr);
  world.Add<RebindArch>(world.Create());
  CHECK(added == 1);
  ecs::detail::WorldAccess::RemoveHooksIf(
      world, [](const void *, void *) { return true; }, nullptr);
  world.Add<RebindArch>(world.Create());
  CHECK(added == 1);
}

TEST_CASE("BindEcsHotReload rejects the engine module and a loader with hooks needs an App") {
  ecs::EcsRuntime runtime;
  serialize::TypeRegistry types;
  ShadowCopyModuleLoader loader;
  CHECK_FALSE(serialize::BindEcsHotReload(loader, runtime, types, kEngineModuleId));
  REQUIRE(serialize::BindEcsHotReload(loader, runtime, types, ModuleId{1}));
  const VoidResult loaded = loader.LoadOrReload("no_such_module.dll");
  REQUIRE_FALSE(loaded);
  CHECK(loaded.error().message.find("needs an App") != std::string::npos);
  CHECK_FALSE(platform::AddressInLibrary(nullptr, &types));
}
