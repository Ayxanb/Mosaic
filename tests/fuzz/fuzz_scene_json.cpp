#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <mosaic/ecs/world.hpp>
#include <mosaic/scene/scene.hpp>

#include "fuzz_mutator.hpp"

namespace {

void FuzzSceneBytes(std::span<const std::uint8_t> bytes) {
  static const mosaic::serialize::TypeRegistry kRegistry;
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  mosaic::ecs::World world;
  (void)mosaic::scene::InstantiateSceneFromJsonText(world, text, kRegistry);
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

  auto as_bytes = [](std::string_view sv) {
    return std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t *>(sv.data()),
                                         sv.size());
  };
  const std::array<std::span<const std::uint8_t>, 4> seeds{as_bytes(kSeed0), as_bytes(kSeed1),
                                                           as_bytes(kSeed2), as_bytes(kSeed3)};
  mosaic::fuzz::RunMutatedCorpus(0x5343454E454A534Full, seeds, 1u, 640u, FuzzSceneBytes);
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
