#include <mosaic/assets/mesh_lods.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include <meshoptimizer.h>

namespace mosaic::assets {

namespace {

/* Part of the size of the mesh that one level may move the surface by. */
constexpr f32 kMaxError = 0.1f;
/* A level that saves less than this is not worth its indices. */
constexpr f32 kMaxKept = 0.85f;

/* Normal and texture coordinate, which follow each other in a vertex. */
constexpr size_t kAttributeCount = 5u;
static_assert(offsetof(MeshVertex, v) ==
              offsetof(MeshVertex, nx) + (kAttributeCount - 1u) * sizeof(f32));

/* What simplification relies on: whole triangles, indices within the vertices, finite numbers. */
[[nodiscard]] bool IsWellFormed(const LoadedMesh &mesh) noexcept {
  return mesh.indices.size() % 3u == 0u && mesh.indices.size() <= U32_MAX / 2u &&
         std::ranges::all_of(mesh.indices,
                             [&](u32 index) { return index < mesh.vertices.size(); }) &&
         std::ranges::all_of(mesh.vertices, [](const MeshVertex &vertex) {
           return std::isfinite(vertex.px + vertex.py + vertex.pz + vertex.nx + vertex.ny +
                                vertex.nz + vertex.u + vertex.v);
         });
}

/* How much a change of each attribute counts next to a change of position by the size of the
   mesh. Coordinates that repeat a texture many times are brought back to a range of 1. */
[[nodiscard]] std::array<f32, kAttributeCount> AttributeWeights(const LoadedMesh &mesh) noexcept {
  f32 range = 1.0f;
  for (const MeshVertex &vertex : mesh.vertices)
    range = std::max({range, std::abs(vertex.u), std::abs(vertex.v)});
  return {0.5f, 0.5f, 0.5f, 1.0f / range, 1.0f / range};
}

} /* anonymous namespace */

std::vector<MeshLodRange> AppendMeshLods(LoadedMesh &mesh, const MeshLodSettings &settings) {
  const size_t full = mesh.indices.size();
  if (full / 3u < std::max(settings.min_triangles, 1u) || settings.max_levels < 2u ||
      !(settings.reduction > 0.0f && settings.reduction < 1.0f) || !IsWellFormed(mesh))
    return {};

  const size_t vertex_count = mesh.vertices.size();
  const f32 *positions = &mesh.vertices[0].px;
  const f32 *attributes = &mesh.vertices[0].nx;
  const std::array<f32, kAttributeCount> weights = AttributeWeights(mesh);
  const f32 scale = meshopt_simplifyScale(positions, vertex_count, sizeof(MeshVertex));

  std::vector<MeshLodRange> levels{{.index_count = static_cast<u32>(full)}};
  std::vector<u32> source = mesh.indices;
  std::vector<u32> made;
  while (levels.size() < settings.max_levels) {
    const auto target =
        static_cast<size_t>(static_cast<f64>(source.size() / 3u) * settings.reduction) * 3u;
    made.resize(source.size());
    f32 error = 0.0f;
    made.resize(meshopt_simplifyWithAttributes(
        made.data(), source.data(), source.size(), positions, vertex_count, sizeof(MeshVertex),
        attributes, sizeof(MeshVertex), weights.data(), kAttributeCount, nullptr, target, kMaxError,
        meshopt_SimplifyPrune, &error));
    if (made.empty() ||
        static_cast<f64>(made.size()) > static_cast<f64>(source.size()) * f64{kMaxKept} ||
        mesh.indices.size() + made.size() > U32_MAX)
      break;
    meshopt_optimizeVertexCache(made.data(), made.data(), made.size(), vertex_count);
    /* Each level is made from the one before, so the errors add up. */
    levels.push_back({.first_index = static_cast<u32>(mesh.indices.size()),
                      .index_count = static_cast<u32>(made.size()),
                      .error = levels.back().error + error * scale});
    mesh.indices.insert(mesh.indices.end(), made.begin(), made.end());
    source.swap(made);
  }
  return levels.size() > 1u ? levels : std::vector<MeshLodRange>{};
}

} /* namespace mosaic::assets */
