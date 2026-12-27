#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/audio/audio_runtime.hpp>

#include "../data/tone_ogg.inl"
#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"

namespace {

void FuzzAudioBytes(std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || bytes.size() > 256u * 1024u)
    return;
  /* Runtime stays uninitialized: LoadSound decodes synchronously without opening a device. */
  static mosaic::audio::Runtime runtime;
  const std::array<mosaic::fuzz::MemZipEntry, 1> entries{{{"sound.bin", bytes}}};
  const std::vector<std::uint8_t> zip = mosaic::fuzz::MakeStoredZip(entries);
  mosaic::Assets assets;
  if (!assets.MountZipMemory("fuzz", zip, 0))
    return;
  runtime.SetAssets(&assets);
  (void)runtime.LoadSound("sound.bin");
  runtime.SetAssets(nullptr);
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
std::vector<std::uint8_t> MakeTinyWav() {
  std::vector<std::uint8_t> wav = {
      'R',  'I',  'F',  'F',  0x44, 0x00, 0x00, 0x00, 'W',  'A',  'V',  'E',  'f',  'm',  't',
      ' ',  0x10, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x40, 0x1F, 0x00, 0x00, 0x80, 0x3E,
      0x00, 0x00, 0x02, 0x00, 0x10, 0x00, 'd',  'a',  't',  'a',  0x20, 0x00, 0x00, 0x00,
  };
  wav.resize(wav.size() + 32u, 0u);
  return wav;
}

void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  const std::vector<std::uint8_t> wav = MakeTinyWav();
  static constexpr std::array<std::uint8_t, 42> kFlacSeed = {
      'f',  'L',  'a',  'C',  0x80, 0x00, 0x00, 0x22, 0x10, 0x00, 0x10, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x0A, 0xC4, 0x40, 0xF0, 0x00, 0x00, 0x00, 0x00,
  };
  static constexpr std::array<std::uint8_t, 16> kMp3Seed = {
      0xFF, 0xFB, 0x90, 0x64, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };

  const std::array<std::span<const std::uint8_t>, 4> seeds{
      wav,
      std::span<const std::uint8_t>(kToneOgg, sizeof(kToneOgg)),
      kFlacSeed,
      kMp3Seed,
  };
  mosaic::fuzz::RunMutatedCorpus(0x415544494F444543ull, seeds, 4u, 256u, FuzzAudioBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzAudioBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
