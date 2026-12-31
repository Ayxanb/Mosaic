#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <mosaic/assets/texture_loader.hpp>

#include "fuzz_mutator.hpp"

namespace {

/* Every format, by its magic: DDS and KTX2 are ours, the plain images go to stb_image. */
void FuzzTextureBytes(std::span<const std::uint8_t> bytes) {
  (void)mosaic::assets::DecodeTextureFromMemory(bytes, true, false);
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  /* DDS, KTX2, PNG and JPEG seeds behind their magic. */
  std::array<std::uint8_t, 160> dds_seed{};
  dds_seed[0] = 'D';
  dds_seed[1] = 'D';
  dds_seed[2] = 'S';
  dds_seed[3] = ' ';
  dds_seed[4] = 124u;
  dds_seed[12] = 4u;
  dds_seed[16] = 4u;
  dds_seed[28] = 1u;
  dds_seed[76] = 32u;
  dds_seed[80] = 0x04u;
  dds_seed[84] = 'D';
  dds_seed[85] = 'X';
  dds_seed[86] = 'T';
  dds_seed[87] = '5';

  /* A conforming 4x4 RGBA8 container: header, one level entry, descriptor, 64 bytes of texels. */
  std::array<std::uint8_t, 212> ktx2_seed{};
  static constexpr std::array<std::uint8_t, 12> kKtx2Magic = {
      0xABu, 0x4Bu, 0x54u, 0x58u, 0x20u, 0x32u, 0x30u, 0xBBu, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  for (std::size_t i = 0u; i < kKtx2Magic.size(); ++i)
    ktx2_seed[i] = kKtx2Magic[i];
  ktx2_seed[12] = 37u;
  ktx2_seed[20] = 4u;
  ktx2_seed[24] = 4u;
  ktx2_seed[16] = 1u;   /* typeSize */
  ktx2_seed[36] = 1u;   /* faceCount */
  ktx2_seed[40] = 1u;   /* levelCount */
  ktx2_seed[48] = 104u; /* dfdByteOffset */
  ktx2_seed[52] = 44u;  /* dfdByteLength */
  ktx2_seed[80] = 148u; /* level byteOffset */
  ktx2_seed[88] = 64u;  /* level byteLength */
  ktx2_seed[96] = 64u;
  ktx2_seed[104] = 44u; /* dfdTotalSize */
  ktx2_seed[112] = 2u;  /* versionNumber */
  ktx2_seed[114] = 40u; /* descriptorBlockSize */
  ktx2_seed[116] = 1u;  /* colorModel RGBSDA */
  ktx2_seed[117] = 1u;
  ktx2_seed[118] = 1u; /* linear transfer */
  ktx2_seed[124] = 4u; /* bytesPlane0 */

  static constexpr std::array<std::uint8_t, 32> kPngSeed = {
      0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au, 0x00u, 0x00u, 0x00u,
      0x0Du, 0x49u, 0x48u, 0x44u, 0x52u, 0x00u, 0x00u, 0x00u, 0x02u, 0x00u, 0x00u,
      0x00u, 0x02u, 0x08u, 0x06u, 0x00u, 0x00u, 0x00u, 0x72u, 0xB6u, 0x0Du};

  static constexpr std::array<std::uint8_t, 24> kJpgSeed = {
      0xFFu, 0xD8u, 0xFFu, 0xE0u, 0x00u, 0x10u, 0x4Au, 0x46u, 0x49u, 0x46u, 0x00u, 0x01u,
      0x01u, 0x00u, 0x00u, 0x01u, 0x00u, 0x01u, 0x00u, 0x00u, 0xFFu, 0xD9u, 0x00u, 0x00u};

  const std::array<std::span<const std::uint8_t>, 4> tex_seeds{dds_seed, ktx2_seed, kPngSeed,
                                                               kJpgSeed};
  mosaic::fuzz::RunMutatedCorpus(0x5445584445434F44ull, tex_seeds, 4u, 320u, FuzzTextureBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzTextureBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
