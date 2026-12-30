#pragma once

#include <string>
#include <string_view>

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>

MOSAIC_REFLECT_ENUM(::mosaic::gfx::MaterialBlendMode, Opaque, AlphaClip, AlphaBlend, Additive)

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx_3d {

/// A material as a JSON file stores it: the parameters of GpuMaterial, with textures named by their
/// virtual path. An empty path means no texture. A file may leave out any field.
struct MaterialAsset {
  static constexpr u32 kSchemaVersion = 1u;

  u32 schema_version = kSchemaVersion;
  glm::vec4 base_color{1.0f};
  f32 metallic = 0.0f;
  f32 roughness = 0.5f;
  glm::vec3 emissive_color{1.0f};
  f32 emissive_strength = 0.0f;
  /// Color, read as sRGB where the file does not say.
  std::string albedo_map{};
  std::string normal_map{};
  /// Occlusion, roughness and metallic in R, G and B; multiplies the factors above.
  std::string orm_map{};
  /// Color, like albedo_map.
  std::string emissive_map{};
  std::string height_map{};
  f32 normal_scale = 1.0f;
  f32 uv_scale = 1.0f;
  gfx::MaterialBlendMode blend_mode = gfx::MaterialBlendMode::Opaque;
  f32 alpha_cutoff = 0.5f;
  bool double_sided = false;
  bool receive_shadows = true;
  bool apply_fog = true;
  /// See GpuMaterial: these act on the GPU-driven path only.
  f32 displacement_scale = 0.0f;
  f32 tessellation_factor = 0.0f;
  f32 parallax_scale = 0.0f;

  bool operator==(const MaterialAsset &) const = default;
};

/// Reads a mounted material file with the patches of higher packs applied. Unknown keys are
/// ignored. Fails with UnsupportedFormat for another schema_version.
[[nodiscard]] MOSAIC_GFX_3D_API Result<MaterialAsset> LoadMaterialAsset(const Assets &assets,
                                                                        std::string_view path);

/// The same from parsed JSON; `origin` names the source in errors.
[[nodiscard]] MOSAIC_GFX_3D_API Result<MaterialAsset> ReadMaterialAsset(JsonView json,
                                                                        std::string_view origin);

/// The JSON object ReadMaterialAsset reads, with every field.
[[nodiscard]] MOSAIC_GFX_3D_API Result<JsonValue> WriteMaterialAsset(const MaterialAsset &material);

} // namespace mosaic::gfx_3d

MOSAIC_REFLECT_BEGIN(::mosaic::gfx_3d::MaterialAsset)
MOSAIC_REFLECT_FIELD(schema_version)
MOSAIC_REFLECT_FIELD_AS(base_color, Color)
MOSAIC_REFLECT_FIELD_META(metallic, .min = 0.0, .max = 1.0)
MOSAIC_REFLECT_FIELD_META(roughness, .min = 0.0, .max = 1.0)
MOSAIC_REFLECT_FIELD_AS(emissive_color, Color)
MOSAIC_REFLECT_FIELD_META(emissive_strength, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(albedo_map, .hint = FieldHint::Path, .asset = "texture")
MOSAIC_REFLECT_FIELD_META(normal_map, .hint = FieldHint::Path, .asset = "texture")
MOSAIC_REFLECT_FIELD_META(orm_map, .hint = FieldHint::Path,
                          .label = "Occlusion, roughness, metallic", .asset = "texture")
MOSAIC_REFLECT_FIELD_META(emissive_map, .hint = FieldHint::Path, .asset = "texture")
MOSAIC_REFLECT_FIELD_META(height_map, .hint = FieldHint::Path, .asset = "texture")
MOSAIC_REFLECT_FIELD_META(normal_scale, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(uv_scale, .min = 0.0)
MOSAIC_REFLECT_FIELD(blend_mode)
MOSAIC_REFLECT_FIELD_META(alpha_cutoff, .min = 0.0, .max = 1.0)
MOSAIC_REFLECT_FIELD(double_sided)
MOSAIC_REFLECT_FIELD(receive_shadows)
MOSAIC_REFLECT_FIELD(apply_fog)
MOSAIC_REFLECT_FIELD_META(displacement_scale, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(tessellation_factor, .min = 0.0)
MOSAIC_REFLECT_FIELD_META(parallax_scale, .min = 0.0)
MOSAIC_REFLECT_END()
