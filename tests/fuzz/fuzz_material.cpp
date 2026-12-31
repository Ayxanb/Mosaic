#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <mosaic/base/json.hpp>
#include <mosaic/gfx_3d/material_asset.hpp>

#include "fuzz_mutator.hpp"

namespace {

void FuzzMaterialBytes(std::span<const std::uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  const auto json = mosaic::JsonValue::Parse(text);
  if (!json)
    return;
  if (const auto material = mosaic::gfx_3d::ReadMaterialAsset(json->View(), "fuzz"))
    (void)mosaic::gfx_3d::WriteMaterialAsset(*material);
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  FuzzMaterialBytes(std::span<const std::uint8_t>(data, size));
#if !defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  mosaic::fuzz::RunTextCorpusOnce(
      0x4D4154455249414Cull,
      {R"({"schema_version":1,"base_color":[1,0.5,0.25,1],"metallic":0.5,"roughness":1,"blend_mode":"Opaque"})",
       R"({"schema_version":2})"},
      640u, FuzzMaterialBytes);
#endif
  return 0;
}
