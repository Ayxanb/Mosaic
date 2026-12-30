#pragma once

// Coarser versions of a mesh for objects that are small on the screen.

#include <vector>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>

namespace mosaic::assets {

/// One level of detail: a range of LoadedMesh::indices.
struct MeshLodRange {
  u32 first_index = 0u;
  u32 index_count = 0u;
  /// Estimate of how far the surface is from that of the full mesh, in the units of the positions.
  /// Single points can be about twice as far away.
  f32 error = 0.0f;
};

struct MeshLodSettings {
  /// Smaller meshes stay as they are.
  u32 min_triangles = 1024u;
  /// Including the full mesh.
  u32 max_levels = 4u;
  /// Triangles of a level relative to the one before.
  f32 reduction = 0.35f;
};

/// Appends coarser versions of the whole triangle list to mesh.indices, which all use the vertices
/// that are there, and returns the levels from the finest, which is the mesh itself, to the
/// coarsest. Empty, with the mesh unchanged, when it is too small, malformed or cannot be made
/// simpler. Borders and texture seams stay closed; submeshes are not told apart.
///
/// Slow for large meshes, so call it on a background job. Not for meshes whose vertices are moved
/// by a skeleton or morph targets: the error is that of the pose in the file.
[[nodiscard]] MOSAIC_ASSETS_API std::vector<MeshLodRange>
AppendMeshLods(LoadedMesh &mesh, const MeshLodSettings &settings = {});

} // namespace mosaic::assets
