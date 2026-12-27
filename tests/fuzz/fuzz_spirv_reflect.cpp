#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "spirv_reflect.hpp"

#include "fuzz_mutator.hpp"

namespace {

void FuzzSpirvBytes(std::span<const std::uint8_t> bytes) {
  (void)mosaic::cook::ReflectSpirv(bytes);
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
void Op(std::vector<std::uint32_t> &words, std::uint32_t opcode,
        std::initializer_list<std::uint32_t> operands) {
  words.push_back((static_cast<std::uint32_t>(operands.size() + 1u) << 16u) | opcode);
  words.insert(words.end(), operands);
}

/* A compute module with a uniform block, a push-constant block and an array of blocks: every
 * instruction the reflector reads. */
std::vector<std::uint8_t> MakeModule() {
  std::vector<std::uint32_t> words = {0x07230203u, 0x00010600u, 0u, 32u, 0u};
  Op(words, 15u, {5u, 20u, 0x6E69616Du, 0u, 12u}); /* OpEntryPoint GLCompute "main" */
  Op(words, 16u, {20u, 17u, 8u, 8u, 1u});          /* LocalSize */
  Op(words, 5u, {6u, 0x68737550u, 0u});            /* OpName "Push" */
  Op(words, 72u, {6u, 0u, 35u, 0u});               /* Offset */
  Op(words, 72u, {6u, 0u, 7u, 16u});               /* MatrixStride */
  Op(words, 72u, {6u, 0u, 5u});                    /* ColMajor */
  Op(words, 72u, {6u, 1u, 35u, 64u});
  Op(words, 71u, {6u, 2u});      /* Block */
  Op(words, 71u, {8u, 6u, 16u}); /* ArrayStride */
  Op(words, 72u, {9u, 0u, 35u, 0u});
  Op(words, 72u, {9u, 1u, 35u, 16u});
  Op(words, 71u, {9u, 2u});
  Op(words, 71u, {12u, 34u, 0u}); /* DescriptorSet */
  Op(words, 71u, {12u, 33u, 3u}); /* Binding */
  Op(words, 22u, {1u, 32u});      /* float */
  Op(words, 23u, {2u, 1u, 4u});   /* float4 */
  Op(words, 24u, {3u, 2u, 4u});   /* float4x4 */
  Op(words, 21u, {4u, 32u, 0u});  /* uint */
  Op(words, 43u, {4u, 5u, 3u});   /* 3u */
  Op(words, 30u, {6u, 3u, 1u});   /* struct Push */
  Op(words, 32u, {7u, 9u, 6u});   /* push-constant pointer */
  Op(words, 28u, {8u, 2u, 5u});   /* float4[3] */
  Op(words, 30u, {9u, 2u, 8u});   /* struct Frame */
  Op(words, 29u, {10u, 9u});      /* Frame[] */
  Op(words, 32u, {11u, 2u, 10u}); /* uniform pointer */
  Op(words, 59u, {11u, 12u, 2u});
  Op(words, 59u, {7u, 13u, 9u});

  std::vector<std::uint8_t> bytes;
  bytes.reserve(words.size() * 4u);
  for (const std::uint32_t word : words) {
    for (std::uint32_t shift = 0u; shift < 32u; shift += 8u)
      bytes.push_back(static_cast<std::uint8_t>(word >> shift));
  }
  return bytes;
}

void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  const std::vector<std::uint8_t> module_bytes = MakeModule();
  const std::array<std::span<const std::uint8_t>, 1> seeds{module_bytes};
  mosaic::fuzz::RunMutatedCorpus(0x5350495256524546ull, seeds, 20u, 4000u, FuzzSpirvBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzSpirvBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
