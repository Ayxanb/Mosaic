#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <mosaic/assets/zip_pack.hpp>

#include "fuzz_mutator.hpp"

namespace {

void FuzzZipBytes(std::span<const std::uint8_t> bytes) {
  mosaic::ZipOpenOptions opts{};
  opts.max_entry_uncompressed_bytes = 256u * 1024u;
  opts.max_total_uncompressed_bytes = 1024u * 1024u;
  opts.max_compression_ratio = 20u;
  opts.max_entries = 64u;
  auto pack = mosaic::ZipPack::OpenMemory(bytes, opts);
  if (pack) {
    for (const auto &name : pack->ListEntries()) {
      (void)pack->ReadEntry(name);
    }
  }
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  /* Local file header + EOCD seeds. */
  static constexpr std::array<std::uint8_t, 52> kZipSeed = {
      0x50u, 0x4Bu, 0x03u, 0x04u, 0x14u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
      0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u,
      0x04u, 0x00u, 0x00u, 0x00u, 0x50u, 0x4Bu, 0x05u, 0x06u, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u,
      0x00u, 0x01u, 0x00u, 0x2Eu, 0x00u, 0x00u, 0x00u, 0x1Eu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
  const std::array<std::span<const std::uint8_t>, 1> zip_seeds{kZipSeed};
  mosaic::fuzz::RunMutatedCorpus(0x5A49505041434B31ull, zip_seeds, 4u, 256u, FuzzZipBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzZipBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
