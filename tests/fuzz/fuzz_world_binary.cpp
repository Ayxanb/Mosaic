#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/serialize/component_metadata.hpp>
#include <mosaic/serialize/world_serializer.hpp>

#include "fuzz_mutator.hpp"

struct FuzzInventoryComponent {
  std::string label;
  std::vector<u32> counts;
};

MOSAIC_REFLECT_BEGIN(FuzzInventoryComponent)
MOSAIC_REFLECT_FIELD(label)
MOSAIC_REFLECT_FIELD(counts)
MOSAIC_REFLECT_END()

namespace {

const mosaic::serialize::TypeRegistry &FuzzRegistry() {
  static const mosaic::serialize::TypeRegistry kReg = []() {
    mosaic::serialize::TypeRegistry reg;
    (void)reg.Register<FuzzInventoryComponent>("mosaic.fuzz.inventory", "Fuzz Inventory", "Fuzz");
    return reg;
  }();
  return kReg;
}

void FuzzWorldSerializerBytes(std::span<const std::uint8_t> bytes) {
  mosaic::ecs::World world;
  (void)mosaic::serialize::LoadWorldFromBlob(world, FuzzRegistry(), bytes);
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  /* WorldSerializer ("MOSW" v1, v2 and v3 seeds with multi-entity components,
   * reflected vectors, and ChildOf relations). */
  std::vector<std::uint8_t> mosw_v3;
  {
    mosaic::ecs::World seed_world;
    const mosaic::ecs::Entity root = seed_world.Spawn();
    seed_world.Add<mosaic::ecs::NameComponent>(root).Set("FuzzRoot");
    auto &root_tr = seed_world.Add<mosaic::ecs::TransformComponent>(root);
    root_tr.position = {1.0f, 2.0f, 3.0f};
    seed_world.Add<FuzzInventoryComponent>(
        root, FuzzInventoryComponent{.label = "stash", .counts = {4u, 8u, 15u, 16u}});

    const mosaic::ecs::Entity child = seed_world.Spawn();
    seed_world.Add<mosaic::ecs::NameComponent>(child).Set("FuzzChild");
    auto &child_tr = seed_world.Add<mosaic::ecs::TransformComponent>(child);
    child_tr.position = {-2.0f, 0.5f, 4.0f};
    seed_world.Add<FuzzInventoryComponent>(
        child, FuzzInventoryComponent{.label = "pack", .counts = {1u, 2u}});
    seed_world.AddRelation<mosaic::ecs::ChildOf>(child, root);

    seed_world.SetOrigin({4096.0, 0.0, -8192.0});
    mosaic::serialize::SaveWorldToBlob(seed_world, FuzzRegistry(), mosw_v3);
  }
  std::vector<std::uint8_t> mosw_v2 = mosw_v3;
  if (mosw_v2.size() >= 5u)
    mosw_v2[4] = 2u;
  std::vector<std::uint8_t> mosw_v1 = mosw_v3;
  if (mosw_v1.size() >= 6u) {
    mosw_v1[4] = 1u;
    mosw_v1[5] = 0u;
  }
  const std::array<std::span<const std::uint8_t>, 3> world_seeds{mosw_v3, mosw_v2, mosw_v1};
  mosaic::fuzz::RunMutatedCorpus(0x4D4F5357574F524Cull, world_seeds, 4u, 256u,
                                 FuzzWorldSerializerBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  const std::span<const std::uint8_t> bytes(data, size);
  FuzzWorldSerializerBytes(bytes);
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}

#if defined(MOSAIC_FUZZ_STANDALONE)
int main() {
  const std::uint8_t empty = 0u;
  (void)LLVMFuzzerTestOneInput(&empty, 0u);
  return 0;
}
#endif
