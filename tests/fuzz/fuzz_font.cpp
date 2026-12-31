#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <mosaic/gfx/font_atlas.hpp>

#include "fuzz_mutator.hpp"

namespace {

void DrawText(std::span<const std::uint8_t> bytes, mosaic::gfx::FontRenderMode mode, u32 page,
              std::span<const u32> text) {
  mosaic::gfx::FontAtlasConfig config;
  config.page_width = page;
  config.page_height = page;
  config.max_pages = 2u;
  config.mode = mode;
  auto atlas = mosaic::gfx::FontAtlas::CreateFromTtfMemory(bytes, config);
  if (!atlas)
    return;
  (void)atlas->Metrics(16.0f);
  u32 previous = 0u;
  for (const u32 codepoint : text) {
    (void)atlas->ResolveGlyph(codepoint, 24.0f);
    (void)atlas->Kerning(previous, codepoint, 24.0f);
    previous = codepoint;
  }
}

void FuzzFontBytes(std::span<const std::uint8_t> bytes) {
  static constexpr u32 kText[] = {'A', 'o', 'V', 0xF6u, ' ', 0x4E00u, 0x1F600u, 0xFFFFFFFFu};
  DrawText(bytes, mosaic::gfx::FontRenderMode::Bitmap, 256u, kText);
  /* A distance field costs far more per pixel, so it draws two glyphs on small pages. */
  if (bytes.size() < 4096u)
    DrawText(bytes, mosaic::gfx::FontRenderMode::Sdf, 64u, std::span(kText).first(2u));
}

#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
/* The fonts in the corpus folder reach the outlines; this one covers the table directory. */
void RunSmokeCorpusOnce() {
  static bool ran = false;
  if (ran)
    return;
  ran = true;

  std::vector<std::uint8_t> directory(12u + 9u * 16u, 0u);
  directory[1] = 1u; /* version 1.0 */
  directory[5] = 9u; /* numTables */
  static constexpr char kTags[][5] = {"cmap", "glyf", "head", "hhea", "hmtx",
                                      "kern", "loca", "maxp", "GPOS"};
  for (std::size_t i = 0u; i < 9u; ++i) {
    for (std::size_t c = 0u; c < 4u; ++c)
      directory[12u + 16u * i + c] = static_cast<std::uint8_t>(kTags[i][c]);
    directory[12u + 16u * i + 11u] = 12u; /* every table starts at the directory itself */
  }
  const std::span<const std::uint8_t> seeds[] = {directory};
  mosaic::fuzz::RunMutatedCorpus(0x464F4E5453454544ull, seeds, 4u, 640u, FuzzFontBytes);
}
#endif

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzFontBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  RunSmokeCorpusOnce();
#endif
  return 0;
}
