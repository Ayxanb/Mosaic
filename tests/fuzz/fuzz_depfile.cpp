#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "depfile.hpp"
#include "fuzz_mutator.hpp"

namespace {

void FuzzDepfileBytes(std::span<const std::uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  if (const auto deps = mosaic::cook::ParseDepfile(text))
    (void)mosaic::cook::FormatDepfile("out.spv", *deps);
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzDepfileBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x44455046494C4553ull,
      {"out.spv: C:/inc/a\\ b.slang \\\n  /inc/$$c.slang /inc/\\#d.slang\n",
       "a b: c\\\\ d\n\ne : f"},
      640u, FuzzDepfileBytes);
#endif
  return 0;
}
