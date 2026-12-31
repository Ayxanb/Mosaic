#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <mosaic/assets/assets.hpp>

#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"
#include "modules/editor_play/output_log.hpp"
#include "shader_tools/shader_build.hpp"

namespace {

using namespace mosaic::editor;

/* Shader sources, and the output of compilers and games. */
void FuzzText(std::span<const std::uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  (void)ShaderEntries(text);
  (void)ParseCompileLog(text);

  const std::array<mosaic::fuzz::MemZipEntry, 2> entries{
      {{"s/main.slang", bytes}, {"s/lib/part.slang", bytes}}};
  mosaic::Assets assets;
  if (assets.MountZipMemory("fuzz", mosaic::fuzz::MakeStoredZip(entries), 0))
    (void)ShaderDependencies(assets, "s/main.slang");

  /* Output arrives in pieces that end anywhere. */
  OutputLog log;
  log.Append(text.substr(0u, text.size() / 3u));
  log.Append(text.substr(text.size() / 3u));
  log.Finish();
  for (const OutputLine &line : log.Lines())
    (void)FindSourcePlace(line.text);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzText(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x4544495454455854ull,
      {"#include \"lib/part.slang\"\nimport noise.simplex;\n__include util;\n"
       "[shader(\"fragment\")]\nfloat4 fragmentMain() : SV_Target { return 0; }\n",
       "\x1b[31msrc/a.cpp:12:3: error: x\x1b[0m\r\nC:\\b.cpp(7,2): warning C4100\n"},
      640u, FuzzText);
#endif
  return 0;
}
