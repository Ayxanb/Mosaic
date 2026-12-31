#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include <mosaic/base/json.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/scene/prefab.hpp>

#include "fuzz_component.hpp"
#include "fuzz_mutator.hpp"

namespace {

constexpr std::string_view kWheel =
    R"({"entities":[{"name":"wheel","components":{"transform":{"position":[0,0,1]}}},)"
    R"({"name":"hub","parent":"wheel","components":{"fuzz.unit":{"label":"hub"}}}]})";

/* The input is the prefab "car", which can nest "wheel" and, against the rules, itself. */
void FuzzPrefabBytes(std::span<const std::uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  auto document = mosaic::JsonValue::Parse(text);
  auto wheel = mosaic::JsonValue::Parse(kWheel);
  if (!document || !wheel)
    return;
  mosaic::scene::PrefabRegistry prefabs;
  if (!prefabs.RegisterPrefab("car", std::move(*document)) ||
      !prefabs.RegisterPrefab("wheel", std::move(*wheel)))
    return;
  const auto &registry = mosaic::fuzz::UnitRegistry();
  mosaic::ecs::World world;
  if (const auto car = mosaic::scene::InstantiatePrefab(world, "car", prefabs, registry))
    (void)mosaic::scene::CreatePrefabFromSubtree(world, car->root, "copy", registry);
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzPrefabBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x505245464142465Aull,
      {R"({"entities":[{"name":"body","components":{"transform":{"position":[1,2,3]}}},{"name":"front","parent":"body","prefab":"wheel","overrides":[{"target_entity_name":"hub","component_name":"fuzz.unit","patch":{"level":3}}]}]})",
       R"({"entities":[{"prefab":"car"}]})"},
      640u, FuzzPrefabBytes);
#endif
  return 0;
}
