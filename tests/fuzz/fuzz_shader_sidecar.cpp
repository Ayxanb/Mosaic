#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "fuzz_mem_zip.hpp"
#include "fuzz_mutator.hpp"

namespace {

void FuzzSidecarBytes(std::span<const std::uint8_t> bytes) {
  const std::array<mosaic::fuzz::MemZipEntry, 1> entries{{{"lit.frag.spv.json", bytes}}};
  mosaic::Assets assets;
  if (!assets.MountZipMemory("fuzz", mosaic::fuzz::MakeStoredZip(entries), 0))
    return;
  const std::array<std::string_view, 1> shaders{"lit.frag"};
  mosaic::gfx::ShaderBlockSizes expected{.push_constants = 32u};
  expected.uniform_blocks.push_back({.type_name = "Camera", .bytes = 64u});
  (void)mosaic::gfx::ValidateShaderBlockSizes(mosaic::rhi::DeviceCaps{}, assets, shaders, expected);
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzSidecarBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x5349444543415253ull,
      {R"({"push_constants":[{"name":"push","size":32}],"bindings":[{"storage_class":"Uniform","type_name":"Camera","size":64,"set":0,"binding":0}]})"},
      320u, FuzzSidecarBytes);
#endif
  return 0;
}
