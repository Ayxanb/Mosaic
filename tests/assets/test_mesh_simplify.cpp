#include <doctest.h>

#include <algorithm>
#include <limits>
#include <span>
#include <vector>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/assets/mesh_lods.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/math/math.hpp>

namespace {

using namespace mosaic;
using assets::AppendMeshLods;
using assets::LoadedMesh;
using assets::MeshLodRange;

[[nodiscard]] glm::vec3 At(const LoadedMesh &mesh, u32 index) {
  const assets::MeshVertex &vertex = mesh.vertices[index];
  return {vertex.px, vertex.py, vertex.pz};
}

} /* namespace */

TEST_SUITE("MeshSimplify") {

  TEST_CASE("Levels get coarser and stay close to the surface") {
    LoadedMesh mesh = assets::MakeSphereMesh(2.0f, 96u, 64u);
    const std::vector<u32> full = mesh.indices;
    const size_t vertices = mesh.vertices.size();
    const std::vector<MeshLodRange> levels = AppendMeshLods(mesh);
    REQUIRE(levels.size() >= 3u);
    REQUIRE(levels.size() <= 4u);
    CHECK(levels[0].first_index == 0u);
    CHECK(levels[0].index_count == full.size());
    CHECK(levels[0].error == 0.0f);
    CHECK(mesh.vertices.size() == vertices);
    CHECK(std::equal(full.begin(), full.end(), mesh.indices.begin()));

    u32 end = 0u;
    for (size_t i = 0u; i < levels.size(); ++i) {
      const MeshLodRange &level = levels[i];
      CHECK(level.first_index == end);
      CHECK(level.index_count % 3u == 0u);
      end += level.index_count;
      REQUIRE(end <= mesh.indices.size());
      if (i == 0u) {
        continue;
      }
      CHECK(level.index_count < levels[i - 1u].index_count / 2u);
      CHECK(level.error > levels[i - 1u].error);
      CHECK(level.error < 0.5f);
      /* The middle of a triangle is where it is farthest from the sphere. */
      f32 farthest = 0.0f;
      const auto indices = std::span(mesh.indices).subspan(level.first_index, level.index_count);
      for (size_t t = 0u; t < indices.size(); t += 3u) {
        const glm::vec3 middle =
            (At(mesh, indices[t]) + At(mesh, indices[t + 1u]) + At(mesh, indices[t + 2u])) / 3.0f;
        farthest = std::max(farthest, 2.0f - glm::length(middle));
      }
      MESSAGE("level ", i, ": ", level.index_count / 3u, " triangles, error ", level.error,
              ", measured ", farthest);
      CHECK(farthest < 3.0f * level.error);
    }
    CHECK(end == mesh.indices.size());
  }

  TEST_CASE("Small, malformed and disabled meshes stay as they are") {
    const LoadedMesh sphere = assets::MakeSphereMesh(1.0f, 64u, 48u);
    const auto unchanged = [](LoadedMesh mesh, const assets::MeshLodSettings &settings = {}) {
      const std::vector<u32> before = mesh.indices;
      return AppendMeshLods(mesh, settings).empty() && mesh.indices == before;
    };
    CHECK(unchanged({}));
    CHECK(unchanged(assets::MakeSphereMesh(1.0f, 8u, 6u)));
    CHECK(unchanged(sphere, {.max_levels = 1u}));
    CHECK(unchanged(sphere, {.reduction = 1.0f}));
    CHECK(unchanged(sphere, {.reduction = std::numeric_limits<f32>::quiet_NaN()}));

    LoadedMesh broken = sphere;
    broken.indices.back() = static_cast<u32>(broken.vertices.size());
    CHECK(unchanged(broken));
    broken = sphere;
    broken.indices.pop_back();
    CHECK(unchanged(broken));
    broken = sphere;
    broken.vertices[5].py = std::numeric_limits<f32>::infinity();
    CHECK(unchanged(broken));
  }
}
