#pragma once

#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/asset_guid.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx_3d/material_asset.hpp>

namespace mosaic::gfx_3d {

/// Geometry that a program makes while it runs, such as terrain. It never changes once made, so
/// copies are cheap and share it, and it can be made on any thread. The engine owns the memory: it
/// may outlive the hot-reloadable library that made it.
class MOSAIC_GFX_3D_API RuntimeMesh {
public:
  /// Holds nothing and draws nothing.
  RuntimeMesh() = default;
  /// A triangle list. Without vertices or indices it draws nothing, which is no error.
  RuntimeMesh(std::vector<assets::MeshVertex> vertices, std::vector<u32> indices);

  [[nodiscard]] std::span<const assets::MeshVertex> Vertices() const noexcept;
  [[nodiscard]] std::span<const u32> Indices() const noexcept;
  /// Whether both share the same geometry; equal contents made twice are not the same.
  [[nodiscard]] bool operator==(const RuntimeMesh &) const noexcept = default;

private:
  friend class MeshAssets;
  std::shared_ptr<const assets::LoadedMesh> data_{};
};

} // namespace mosaic::gfx_3d

namespace mosaic::ecs {

/// Draws the entity with geometry made by the program in place of the file that its
/// MeshAssetComponent names. That component is still needed, for the material and the rest. To
/// change the geometry, assign another RuntimeMesh: the previous one is drawn until the new one is
/// on the GPU. Scenes and world blobs do not keep it; whoever made it makes it again.
struct RuntimeMeshComponent {
  gfx_3d::RuntimeMesh mesh{};
};

/// Names the mesh and the material an entity is drawn with, in a form that scenes and world blobs
/// can keep. gfx_3d::MeshAssets loads them and gives the entity its RenderMeshRefComponent.
struct MeshAssetComponent {
  /// Virtual path of a mesh file, or one of the unit shapes "shape:box", "shape:sphere",
  /// "shape:cylinder" and "shape:plane". Only the path is used, not the GUID.
  assets::AssetRef mesh{};
  /// Which submesh of the file to draw. A model with several needs one entity for each.
  u32 submesh = 0u;
  /// Virtual path of a MaterialAsset file. Empty uses the material the mesh file has.
  assets::AssetRef material{};
  bool visible = true;
  bool casts_shadow = true;
  u32 layer_mask = 0xFFFFFFFFu;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::MeshAssetComponent)
MOSAIC_REFLECT_FIELD_META(mesh, .asset = "mesh")
MOSAIC_REFLECT_FIELD(submesh)
MOSAIC_REFLECT_FIELD_META(material, .asset = "material")
MOSAIC_REFLECT_FIELD(visible)
MOSAIC_REFLECT_FIELD(casts_shadow)
MOSAIC_REFLECT_FIELD(layer_mask)
MOSAIC_REFLECT_END()

namespace mosaic::gfx_3d {

struct MeshAssetsConfig {
  /// Meshes and textures handed to the GPU per Update, in bytes, including RuntimeMesh geometry.
  /// One that is larger still loads.
  u64 upload_bytes_per_update = 32ull * 1024ull * 1024ull;
  u32 max_concurrent_loads = 2u;
};

/// What a MeshAssets holds on the GPU. The bytes are those of the vertices, indices and texels,
/// without the driver's alignment and padding.
struct MeshAssetsMemory {
  u32 meshes = 0u;
  u32 textures = 0u;
  u64 geometry_bytes = 0u;
  u64 texture_bytes = 0u;
};

/// Loads what MeshAssetComponents name and binds it to their entities. Files are read and decoded
/// on mosaic::jobsystem background jobs, each once however many entities name it, and stay loaded
/// until Unload, Clear or destruction. Main thread only.
///
/// Every entity with a MeshAssetComponent gets a RenderMeshRefComponent once its mesh is there, and
/// loses it with the MeshAssetComponent or when the mesh fails to load. Do not register
/// RenderMeshRefComponent for saving in a world that is drawn this way: its handles mean nothing in
/// another run. Skinned meshes are drawn in their bind pose.
///
/// Entities with the same RuntimeMesh share it on the GPU, where it stays while one of them has it.
class MOSAIC_GFX_3D_API MeshAssets {
public:
  /// All three must outlive the object. `assets` is read from worker threads.
  [[nodiscard]] static Result<MeshAssets> Create(rhi::RhiDevice &device, GpuScene &scene,
                                                 const Assets &assets,
                                                 MeshAssetsConfig config = {});

  MeshAssets(MeshAssets &&) noexcept;
  MeshAssets &operator=(MeshAssets &&) noexcept;
  ~MeshAssets();

  /// Starts loading what is newly named, uploads what has been loaded and updates the entities.
  /// Call it once a frame, outside BeginFrame and EndFrame and before
  /// EcsRenderSync::SubmitRenderables. A file that does not load is logged once and is no error
  /// here, see LoadError.
  [[nodiscard]] VoidResult Update(ecs::World &world);

  /// Files being read or waiting for their upload.
  [[nodiscard]] u32 PendingCount() const noexcept;

  /// Why the mesh, material or texture at a virtual path did not load, or null. Valid until the
  /// next call that is not const.
  [[nodiscard]] const Error *LoadError(std::string_view path) const;

  /// Reads a changed mesh, material or texture file again if it is in use, and what is drawn with
  /// it changes when that is done. If the new version does not load, the previous one stays.
  void Reload(std::string_view path);

  /// Draws a material with other values than its file has, such as while it is being edited, until
  /// Reload or Unload.
  [[nodiscard]] VoidResult SetMaterial(std::string_view path, const MaterialAsset &material);

  /// Everything loaded at the moment, whether an entity is drawn with it or not.
  [[nodiscard]] MeshAssetsMemory Memory() const;

  /// Releases everything no entity of the world names.
  void Unload(const ecs::World &world);

  /// Cancels what is loading, waits for reads under way and releases everything. Entities keep
  /// components with stale handles, which are not drawn, until the next Update. Call it before
  /// moving to or from the Assets object.
  void Clear();

private:
  struct Impl;
  explicit MeshAssets(std::unique_ptr<Impl> impl) noexcept;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::gfx_3d
