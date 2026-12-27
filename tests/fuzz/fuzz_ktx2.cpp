#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <mosaic/assets/texture_loader.hpp>

#if defined(MOSAIC_FUZZ_HAS_COOK)
#include "ktx2_writer.hpp"
#endif

#include "fuzz_mutator.hpp"

namespace {

void FuzzKtx2Bytes(std::span<const std::uint8_t> bytes) {
  (void)mosaic::assets::DecodeKtx2FromMemory(bytes);
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
/* A conforming 4x4 RGBA8 container: header, one level entry, descriptor, 64 bytes of texels. */
std::vector<std::uint8_t> MakeRgba8Seed() {
  std::vector<std::uint8_t> seed(212u, 0u);
  static constexpr std::array<std::uint8_t, 12> kMagic = {0xABu, 0x4Bu, 0x54u, 0x58u, 0x20u, 0x32u,
                                                          0x30u, 0xBBu, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  for (std::size_t i = 0u; i < kMagic.size(); ++i)
    seed[i] = kMagic[i];
  seed[12] = 37u;
  seed[16] = 1u; /* typeSize */
  seed[20] = 4u;
  seed[24] = 4u;
  seed[36] = 1u;   /* faceCount */
  seed[40] = 1u;   /* levelCount */
  seed[48] = 104u; /* dfdByteOffset */
  seed[52] = 44u;  /* dfdByteLength */
  seed[80] = 148u; /* level byteOffset */
  seed[88] = 64u;  /* level byteLength */
  seed[96] = 64u;
  seed[104] = 44u; /* dfdTotalSize */
  seed[112] = 2u;  /* versionNumber */
  seed[114] = 40u; /* descriptorBlockSize */
  seed[116] = 1u;  /* colorModel RGBSDA */
  seed[117] = 1u;
  seed[118] = 1u; /* linear transfer */
  seed[124] = 4u; /* bytesPlane0 */
  return seed;
}

void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  std::vector<std::vector<std::uint8_t>> corpus{MakeRgba8Seed()};
#if defined(MOSAIC_FUZZ_HAS_COOK)
  /* 8x8 down to 1x1: four 16-byte blocks, then one block per level. */
  const std::array<std::vector<std::uint8_t>, 4> levels{
      std::vector<std::uint8_t>(64u, 0x40u), std::vector<std::uint8_t>(16u, 0x40u),
      std::vector<std::uint8_t>(16u, 0x40u), std::vector<std::uint8_t>(16u, 0x40u)};
  for (const auto format :
       {mosaic::cook::Ktx2Format::Bc7Unorm, mosaic::cook::Ktx2Format::Bc5Unorm}) {
    if (auto encoded = mosaic::cook::EncodeKtx2(format, 8u, 8u, levels))
      corpus.push_back(std::move(*encoded));
  }
#endif

  std::vector<std::span<const std::uint8_t>> seeds(corpus.begin(), corpus.end());
  /* The identifier stays intact so that mutations reach the header and level index. */
  mosaic::fuzz::RunMutatedCorpus(0x4B54583246555A5Aull, seeds, 12u, 6000u, FuzzKtx2Bytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzKtx2Bytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
