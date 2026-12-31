#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include <mosaic/base/hash.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>
#include <mosaic/serialize/world_serializer.hpp>

#include "fuzz_component.hpp"
#include "fuzz_mutator.hpp"

namespace {

const mosaic::serialize::TypeRegistry &FuzzRegistry() { return mosaic::fuzz::UnitRegistry(); }

void FuzzWorldSerializerBytes(std::span<const std::uint8_t> bytes) {
  const auto &registry = FuzzRegistry();
  mosaic::ecs::World world;
  if (mosaic::serialize::LoadWorldFromBlob(world, registry, bytes)) {
    std::vector<std::uint8_t> saved;
    mosaic::serialize::SaveWorldToBlob(world, registry, saved);
  }
}

/* The body hash at byte 16 stops nearly every mutation, and anyone who edits a file can write it.
 */
void FuzzWithValidHash(std::span<const std::uint8_t> bytes) {
  constexpr std::size_t kHeaderBytes = 24u;
  constexpr std::size_t kHashOffset = 16u;
  if (bytes.size() < kHeaderBytes)
    return;
  std::vector<std::uint8_t> blob(bytes.begin(), bytes.end());
  const std::uint64_t hash =
      mosaic::base::Fnv1a64Bytes(blob.data() + kHeaderBytes, blob.size() - kHeaderBytes);
  std::memcpy(blob.data() + kHashOffset, &hash, sizeof(hash));
  FuzzWorldSerializerBytes(blob);
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  /* WorldSerializer ("MOSW" v1 and v2 seeds with multi-entity components,
   * reflected vectors, and ChildOf relations). */
  std::vector<std::uint8_t> mosw_v2;
  {
    mosaic::ecs::World seed_world;
    const mosaic::ecs::Entity root = seed_world.Spawn();
    seed_world.Add<mosaic::ecs::NameComponent>(root).Set("FuzzRoot");
    auto &root_tr = seed_world.Add<mosaic::ecs::TransformComponent>(root);
    root_tr.position = {1.0f, 2.0f, 3.0f};
    auto &scout = seed_world.Add<FuzzUnitComponent>(root);
    scout.label = "scout";
    scout.counts = {4u, 8u, 15u, 16u};
    scout.tags = {"fast", "small"};

    const mosaic::ecs::Entity child = seed_world.Spawn();
    seed_world.Add<mosaic::ecs::NameComponent>(child).Set("FuzzChild");
    auto &child_tr = seed_world.Add<mosaic::ecs::TransformComponent>(child);
    child_tr.position = {-2.0f, 0.5f, 4.0f};
    auto &guard = seed_world.Add<FuzzUnitComponent>(child);
    guard.stance = FuzzStance::Guard;
    guard.target = root;
    mosaic::world::SetParent(seed_world, child, root);
    seed_world.AddRelation<FuzzFollows>(root, child);

    mosaic::serialize::SaveWorldToBlob(seed_world, FuzzRegistry(), mosw_v2);
  }
  std::vector<std::uint8_t> mosw_v1 = mosw_v2;
  if (mosw_v1.size() >= 6u) {
    mosw_v1[4] = 1u;
    mosw_v1[5] = 0u;
  }
  const std::array<std::span<const std::uint8_t>, 2> world_seeds{mosw_v2, mosw_v1};
  mosaic::fuzz::RunMutatedCorpus(0x4D4F5357574F524Cull, world_seeds, 4u, 256u,
                                 FuzzWorldSerializerBytes);
  mosaic::fuzz::RunMutatedCorpus(0x4D4F535748415348ull, world_seeds, 8u, 2000u, FuzzWithValidHash);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  const std::span<const std::uint8_t> bytes(data, size);
  FuzzWorldSerializerBytes(bytes);
  FuzzWithValidHash(bytes);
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
