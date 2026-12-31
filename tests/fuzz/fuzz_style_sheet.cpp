#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <mosaic/ui/style_sheet.hpp>

#include "fuzz_mutator.hpp"

namespace {

constexpr std::string_view kBase =
    R"({"tokens":{"accent":[0.2,0.4,0.9,1],"gap":4},"classes":{"panel":{"bg_color":"$accent"},)"
    R"("button":{"extends":"panel","spacing":"$gap"}}})";

/* The input is a sheet of its own and a patch of another. */
void FuzzStyleSheetBytes(std::span<const std::uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  mosaic::ui::UIStyleSheet sheet;
  if (sheet.LoadJson(text))
    (void)sheet.ResolveClass("button");
  mosaic::ui::UIStyleSheet patched;
  if (patched.LoadJson(kBase) && patched.ApplyMergePatch(text))
    (void)patched.ResolveClass("button");
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzStyleSheetBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x5354594C45534854ull,
      {R"({"tokens":{"accent":"#3366FF","gap":8},"classes":{"button":{"extends":"panel","size_px":[120,32],"padding":[4,4,8,8],"text_color":"$accent","font_path":"fonts/ui.ttf"},"panel":{"extends":"button","border":1}}})"},
      640u, FuzzStyleSheetBytes);
#endif
  return 0;
}
