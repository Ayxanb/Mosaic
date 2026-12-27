#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/assets/skeleton.hpp>
#include <mosaic/assets/texture_loader.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::assets {

/// Interleaved static vertex: position, normal, UV0 and tangent, with the bitangent handedness in
/// tw.
struct MeshVertex {
  f32 px = 0.0f;
  f32 py = 0.0f;
  f32 pz = 0.0f;
  f32 nx = 0.0f;
  f32 ny = 0.0f;
  f32 nz = 0.0f;
  f32 u = 0.0f;
  f32 v = 0.0f;
  f32 tx = 0.0f;
  f32 ty = 0.0f;
  f32 tz = 0.0f;
  f32 tw = 1.0f;
};

/// Up to four influences. joints index the skeleton's arrays; weights are unorm8 and sum to 255, or
/// are all zero for an unweighted vertex.
struct MeshSkinWeight {
  u16 joints[4]{0, 0, 0, 0};
  u8 weights[4]{0, 0, 0, 0};
};
static_assert(sizeof(MeshSkinWeight) == 12);

/// Index range into LoadedMesh::indices; material_index refers to LoadedMesh::materials when that
/// is not empty.
struct SubMesh {
  std::string name;
  u32 first_index = 0;
  u32 index_count = 0;
  u32 material_index = 0;
};

/// Material factors and textures found during import. Each *_image is set only when the loader
/// could decode the corresponding texture.
struct ImportedMaterial {
  std::string name;
  std::array<f32, 4> base_color_factor{1.0f, 1.0f, 1.0f, 1.0f};
  f32 metallic_factor = 0.0f;
  f32 roughness_factor = 0.5f;
  std::array<f32, 3> emissive_factor{0.0f, 0.0f, 0.0f};
  std::string albedo_texture_path;
  std::string normal_texture_path;
  std::string orm_texture_path;
  std::optional<DecodedImage> albedo_image;
  std::optional<DecodedImage> normal_image;
  std::optional<DecodedImage> orm_image;
};

/// CPU mesh: one shared vertex and u32 index buffer (triangle list) split into submeshes.
/// skin_weights is empty for rigid meshes, else parallel to vertices.
struct LoadedMesh {
  std::vector<MeshVertex> vertices;
  std::vector<u32> indices;
  std::vector<SubMesh> submeshes;
  std::vector<MeshSkinWeight> skin_weights; // empty for rigid meshes
  std::optional<SkeletonAsset> skeleton;
  std::vector<AnimationClip> clips;
  std::vector<ImportedMaterial> materials;
};

// All loaders treat their input as untrusted and report malformed data as an
// Error. glTF (.glb/.gltf) loads in every build. Other containers (.fbx, .obj)
// need a build with MOSAIC_ENABLE_IMPORTERS and return UnsupportedFormat without
// it.

/// Parses an in-memory mesh. `format_hint` names the container ("glb", "gltf", "obj", "fbx"); GLB
/// is also recognised by its magic. A .gltf with external buffers fails here; use LoadMesh or
/// LoadMeshFromFile.
///
/// All loaders in this header treat input as untrusted and report malformed data as an Error. glTF
/// loads in every build; other containers need MOSAIC_ENABLE_IMPORTERS and otherwise return
/// UnsupportedFormat.
[[nodiscard]] MOSAIC_ASSETS_API Result<LoadedMesh>
LoadMeshFromMemory(std::span<const u8> bytes, std::string_view format_hint = "glb") noexcept;

/// Loads a mounted asset. External .bin and image URIs resolve relative to its virtual directory
/// and cannot leave the VFS.
[[nodiscard]] MOSAIC_ASSETS_API Result<LoadedMesh> LoadMesh(const Assets &assets,
                                                            std::string_view virtual_path) noexcept;

/// Loads from a UTF-8 filesystem path. External glTF URIs cannot leave the file's directory.
[[nodiscard]] MOSAIC_ASSETS_API Result<LoadedMesh>
LoadMeshFromFile(std::string_view path_utf8) noexcept;

/// Loads the glTF clips that drive joints of `target_skeleton`, matching channels by exact joint
/// name or with the namespace prefix stripped (e.g. mixamorig:Hips). Animated clips come first,
/// then clips with more tracks.
[[nodiscard]] MOSAIC_ASSETS_API Result<std::vector<AnimationClip>>
LoadAnimationClipsFromMemory(std::span<const u8> bytes,
                             const SkeletonAsset &target_skeleton) noexcept;

/// LoadAnimationClipsFromMemory for a mounted asset. Like LoadMesh, source formats other than glTF
/// need MOSAIC_ENABLE_IMPORTERS.
[[nodiscard]] MOSAIC_ASSETS_API Result<std::vector<AnimationClip>>
LoadAnimationClips(const Assets &assets, std::string_view virtual_path,
                   const SkeletonAsset &target_skeleton) noexcept;

/// The same for a standalone file: glTF, or with importers other formats such as a Mixamo FBX.
[[nodiscard]] MOSAIC_ASSETS_API Result<std::vector<AnimationClip>>
LoadAnimationClipsFromFile(std::string_view path_utf8,
                           const SkeletonAsset &target_skeleton) noexcept;

} // namespace mosaic::assets
