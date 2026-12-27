#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <mosaic/assets/pack_manifest.hpp>

#include "fuzz_mutator.hpp"

namespace {

void FuzzManifestBytes(std::span<const std::uint8_t> bytes) {
  std::string_view input(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  (void)mosaic::ParsePackManifest(input);
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  static constexpr char kSeed0[] =
      R"({"id":"base","version":"1.0.0","host_api":">=0.1.0 <2.0.0","load_order":0})";
  static constexpr char kSeed1[] =
      R"({"id":"mod.a","version":"2.3.4","deps":[{"id":"base","version":">=1.0.0"}],"conflicts":["mod.b"]})";
  static constexpr char kSeed2[] = R"({"id":"","version":"99999.0.0","deps":[123,null,{}]})";
  static constexpr char kSeed3[] = R"({"a":{"b":{"c":{"d":{"e":[1,2,3]}}}}})";

  auto as_bytes = [](std::string_view sv) {
    return std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t *>(sv.data()),
                                         sv.size());
  };
  const std::array<std::span<const std::uint8_t>, 4> seeds{as_bytes(kSeed0), as_bytes(kSeed1),
                                                           as_bytes(kSeed2), as_bytes(kSeed3)};
  mosaic::fuzz::RunMutatedCorpus(0x4D414E4946455354ull, seeds, 1u, 320u, FuzzManifestBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzManifestBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
