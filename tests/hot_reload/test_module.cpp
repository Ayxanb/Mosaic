/* Hot-reload test module, built once per MOSAIC_TEST_MODULE_VERSION. The two
 * versions differ in what their system does and in the fields of Health. */

#include <memory>
#include <string>
#include <vector>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "host_types.hpp"

namespace hot_module {

struct Health {
  mosaic::i32 hp = 100;
#if MOSAIC_TEST_MODULE_VERSION == 1
  mosaic::i32 armor = 1;
#else
  mosaic::f32 shield = 5.0f;
#endif
};

struct Poisoned {
  static constexpr mosaic::ecs::StorageMode kStorageMode = mosaic::ecs::StorageMode::Sparse;
  mosaic::f32 seconds = 2.5f;
};

struct Tally {
  mosaic::u32 runs = 0;
};

} /* namespace hot_module */

MOSAIC_REFLECT_BEGIN(hot_module::Health)
MOSAIC_REFLECT_FIELD(hp)
#if MOSAIC_TEST_MODULE_VERSION == 1
MOSAIC_REFLECT_FIELD(armor)
#else
MOSAIC_REFLECT_FIELD(shield)
#endif
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(hot_module::Poisoned)
MOSAIC_REFLECT_FIELD(seconds)
MOSAIC_REFLECT_END()

namespace {

using namespace mosaic;
using hot_module::Health;
using hot_module::Poisoned;
using hot_module::Tally;

constexpr u32 kRevision = MOSAIC_TEST_MODULE_VERSION;
constexpr i64 kStep = kRevision == 1u ? 1 : 10;

struct ScoreSystem final : ecs::System {
  ecs::SystemDescription Describe() const override {
    return {.name = "hot_module.score",
            .reads = ecs::ComponentIds<Health>(),
            .writes = ecs::ComponentIds<hot_test::Score>()};
  }
  void Execute(ecs::SystemContext &context) override {
    for (auto [entity, health, score] : context.world->View<const Health, hot_test::Score>())
      score.total += kStep;
    ++context.resources.Get<Tally>().runs;
  }
};

void OnScoreAdded(ecs::World &, ecs::Entity, void *controls) {
  static_cast<hot_test::Controls *>(controls)->score_added += kRevision;
}

u32 Revision() noexcept { return kRevision; }

VoidResult OnLoad(App &app, std::string_view state) {
  auto *runtime = app.Query<ecs::EcsRuntime>();
  auto *types = app.Query<serialize::TypeRegistry>();
  auto *controls = app.Query<hot_test::Controls>();
  MOSAIC_TRY(types->Register<Health>("hot_module.health", "Health", "Test"));
  MOSAIC_TRY(types->Register<Poisoned>("hot_module.poisoned", "Poisoned", "Test"));
  runtime->Resources().Add<Tally>(CurrentModuleId());
  MOSAIC_TRY(runtime->RegisterSystem(std::make_unique<ScoreSystem>()));

  ecs::World &world = runtime->GetWorld();
  world.RegisterOnComponentAdded<hot_test::Score>(&OnScoreAdded, controls);
  std::vector<ecs::Entity> scored;
  for (auto [entity, score] : world.View<const hot_test::Score>())
    scored.push_back(entity);
  for (const ecs::Entity entity : scored) {
    if (state.empty()) {
      world.Add<Health>(entity);
      world.Add<Poisoned>(entity);
      world.Add<hot_test::Marker>(entity);
      world.Add<hot_test::Flag>(entity);
    }
    if (controls->add_stray && !world.Has<hot_test::Stray>(entity))
      world.Add<hot_test::Stray>(entity);
  }
  controls->revision = &Revision;
  if (controls->fail_revision == kRevision)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "load refused by the test"});
  return {};
}

Result<std::string> OnUnload(App &app) {
  auto *controls = app.Query<hot_test::Controls>();
  ++controls->unload_calls;
  if (controls->fail_unload)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "unload refused by the test"});
  return std::string("state of the previous build");
}

} /* namespace */

extern "C" MOSAIC_HOT_RELOAD_EXPORT mosaic::HotReloadEntry mosaic_hot_reload_query() noexcept {
#if defined(MOSAIC_TEST_BAD_ABI)
  constexpr u64 kHash = mosaic::kToolchainAbiHash ^ 1u;
#else
  constexpr u64 kHash = mosaic::kToolchainAbiHash;
#endif
  return {.abi_hash = kHash, .get_revision = &Revision, .on_load = &OnLoad, .on_unload = &OnUnload};
}
