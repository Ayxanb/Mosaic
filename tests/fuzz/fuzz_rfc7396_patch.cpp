#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>

#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"

namespace {

std::span<const std::uint8_t> AsBytes(std::string_view sv) noexcept {
  return {reinterpret_cast<const std::uint8_t *>(sv.data()), sv.size()};
}

const std::vector<std::uint8_t> &BaseZip() {
  static const std::vector<std::uint8_t> kZip = [] {
    static constexpr std::string_view kMixinA = R"({"armor":5,"speed":3.5,"tags":["base_mixin"]})";
    static constexpr std::string_view kMixinB =
        R"({"$mixins":["mixin_a.json"],"armor":10,"hp":120})";
    static constexpr std::string_view kData =
        R"({"$mixins":["mixin_b.json"],"units":{"rifle":{"hp":100,"tags":["infantry"]}}})";
    const std::array<mosaic::fuzz::MemZipEntry, 3> entries{{
        {"mixin_a.json", AsBytes(kMixinA)},
        {"mixin_b.json", AsBytes(kMixinB)},
        {"data.json", AsBytes(kData)},
    }};
    return mosaic::fuzz::MakeStoredZip(entries);
  }();
  return kZip;
}

void FuzzPatchBytes(std::span<const std::uint8_t> bytes) {
  if (bytes.size() > 256u * 1024u)
    return;
  const std::array<mosaic::fuzz::MemZipEntry, 1> mod_entries{{{"data.json", bytes}}};
  const std::vector<std::uint8_t> mod_zip = mosaic::fuzz::MakeStoredZip(mod_entries);
  mosaic::Assets assets;
  if (assets.MountZipMemory("base", BaseZip(), 0) && assets.MountZipMemory("mod", mod_zip, 10)) {
    (void)assets.ResolvePatchedJson("data.json", 16u);
  }
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  static constexpr std::string_view kSeed0 = R"({"units":{"rifle":{"hp":150,"tags":null}}})";
  static constexpr std::string_view kSeed1 =
      R"({"$mixins":["mixin_a.json","mixin_b.json"],"units":{"sniper":{"hp":80}}})";
  static constexpr std::string_view kSeed2 = R"({"$mixins":["data.json"],"armor":null})";
  static constexpr std::string_view kSeed3 =
      R"({"$mixins":[123,"../escape.json",""],"nested":{"a":[1,2]}})";

  const std::array<std::span<const std::uint8_t>, 4> seeds{AsBytes(kSeed0), AsBytes(kSeed1),
                                                           AsBytes(kSeed2), AsBytes(kSeed3)};
  mosaic::fuzz::RunMutatedCorpus(0x5246433733393621ull, seeds, 1u, 256u, FuzzPatchBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzPatchBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
