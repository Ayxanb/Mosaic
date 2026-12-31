#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/text_table.hpp>

#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"

namespace {

constexpr std::string_view kEnglish = R"({"menu.quit":"Quit","hud.score":"{0} of {1}"})";

void FuzzTextTableBytes(std::span<const std::uint8_t> bytes) {
  const std::array<mosaic::fuzz::MemZipEntry, 2> entries{{
      {"lang/en.json", {reinterpret_cast<const std::uint8_t *>(kEnglish.data()), kEnglish.size()}},
      {"lang/xx.json", bytes},
  }};
  mosaic::Assets assets;
  if (!assets.MountZipMemory("fuzz", mosaic::fuzz::MakeStoredZip(entries), 0))
    return;
  if (const auto table = mosaic::assets::TextTable::Load(assets, "xx"))
    (void)table->Format("hud.score", {"3", "10"});
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzTextTableBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x544558545441424Cull,
      {R"({"menu.quit":"Beenden","hud.score":"{1}/{0} {9} {"})", R"({"menu.quit":7})"}, 320u,
      FuzzTextTableBytes);
#endif
  return 0;
}
