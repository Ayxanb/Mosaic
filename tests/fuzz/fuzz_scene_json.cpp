#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <mosaic/ecs/world.hpp>
#include <mosaic/scene/scene.hpp>

#include "fuzz_component.hpp"
#include "fuzz_mutator.hpp"

namespace {

void FuzzSceneBytes(std::span<const std::uint8_t> bytes) {
  const auto &registry = mosaic::fuzz::UnitRegistry();
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  mosaic::ecs::World world;
  if (const auto scene = mosaic::scene::InstantiateSceneFromJsonText(world, text, registry))
    (void)mosaic::scene::SerializeScene(world, scene->entities, registry);
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  static constexpr char kSeed0[] =
      R"({"packs":[{"id":"base","version":"1.0.0"}],"entities":[)"
      R"({"name":"root","components":{"name":{"version":1,"data":{"name":"root"}},)"
      R"("transform":{"version":1,"data":{"position":[1.0,2.0,3.0]}}}},)"
      R"({"name":"child","parent":"root","components":{"transform":{"position":[0,1,0]}}}]})";
  static constexpr char kSeed1[] = R"({"entities":[{"parent":1},{"parent":0},{"parent":-1}]})";
  static constexpr char kSeed2[] =
      R"({"entities":[{"components":{"unknown":{"version":99}}},{"parent":18446744073709551615}]})";
  static constexpr char kSeed3[] = R"({"entities":[[[[[[{"a":null}]]]]]],"packs":{}})";

  static constexpr char kSeed4[] =
      R"({"schema_version":1,"entities":[{"name":"a","components":{"fuzz.unit":{"version":1,"data":{)"
      R"("label":"scout","counts":[1,2,3],"tags":["x","y"],"target":"b","stance":"Guard",)"
      R"("alive":false,"level":-4,"health":0.5,"home":[1,2,3],"facing":[1,0,0,0]}}},)"
      R"("relations":{"fuzz.follows":["b",1]}},{"name":"b","parent":0}]})";

  auto as_bytes = [](std::string_view sv) {
    return std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t *>(sv.data()),
                                         sv.size());
  };
  const std::array<std::span<const std::uint8_t>, 5> seeds{
      as_bytes(kSeed0), as_bytes(kSeed1), as_bytes(kSeed2), as_bytes(kSeed3), as_bytes(kSeed4)};
  mosaic::fuzz::RunMutatedCorpus(0x5343454E454A534Full, seeds, 1u, 800u, FuzzSceneBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzSceneBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
