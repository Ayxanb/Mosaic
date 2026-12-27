#include <mosaic/gfx_3d/material_asset.hpp>

#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/core/json_reflect.hpp>

namespace mosaic::gfx_3d {

Result<MaterialAsset> ReadMaterialAsset(JsonView json, std::string_view origin) {
  MaterialAsset material;
  std::vector<core::JsonFieldView> fields;
  core::ForEachJsonField(material, [&](core::JsonFieldView field) { fields.push_back(field); });
  MOSAIC_TRY(core::ReadJsonObject(fields, json, origin));
  if (material.schema_version != MaterialAsset::kSchemaVersion) {
    return std::unexpected(Error{ErrorCategory::UnsupportedFormat,
                                 std::string(origin) + ": unknown material schema_version " +
                                     std::to_string(material.schema_version)});
  }
  return material;
}

Result<MaterialAsset> LoadMaterialAsset(const Assets &assets, std::string_view path) {
  MOSAIC_TRY_ASSIGN(const PatchedJsonResult document, assets.ResolvePatchedJson(path));
  return ReadMaterialAsset(document.value.View(), path);
}

Result<JsonValue> WriteMaterialAsset(const MaterialAsset &material) {
  std::vector<core::JsonFieldView> fields;
  core::ForEachJsonField(material, [&](core::JsonFieldView field) { fields.push_back(field); });
  return core::WriteJsonObject(fields);
}

} // namespace mosaic::gfx_3d
