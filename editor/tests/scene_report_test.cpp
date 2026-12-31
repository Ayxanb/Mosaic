#include <doctest/doctest.h>

#include <array>

#include <glm/mat4x4.hpp>

#include <mosaic/gfx_3d/gpu_scene.hpp>

#include "modules/editor_core/scene_report.hpp"
#include "modules/editor_viewport/scene_counts.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;

// Counting never reads the buffers, so handles that name nothing do.
[[nodiscard]] gfx_3d::MeshHandle Mesh(gfx_3d::GpuScene &scene, u32 triangles) {
  const auto mesh = scene.RegisterExternalMesh({.vertex_buffer = rhi::BufferHandle::FromBits(1u),
                                                .index_buffer = rhi::BufferHandle::FromBits(2u),
                                                .vertex_count = 3u,
                                                .index_count = triangles * 3u,
                                                .owns_buffers = false});
  REQUIRE(mesh.has_value());
  return *mesh;
}

} // namespace

TEST_CASE("The counts of a scene are those of its draw queue") {
  gfx_3d::GpuScene scene;
  CHECK(CountScene(scene).objects == 0u);

  const gfx_3d::MeshHandle small = Mesh(scene, 2u);
  const gfx_3d::MeshHandle large = Mesh(scene, 100u);
  const auto red = scene.CreateMaterial({.albedo_bindless = 5u, .normal_bindless = 6u});
  const auto blue = scene.CreateMaterial({.albedo_bindless = 5u, .emissive_bindless = 7u});
  REQUIRE(red.has_value());
  REQUIRE(blue.has_value());

  scene.Submit({.mesh = small, .material = *red});
  scene.Submit({.mesh = small, .material = *red});
  scene.Submit({.mesh = large, .material = *blue});
  const std::array<glm::mat4, 4> places{};
  scene.SubmitInstanced(small, *blue, places);
  // Nothing is drawn for a mesh that is gone.
  scene.Submit({.mesh = {99u, 1u}, .material = *red});

  const SceneCounts counts = CountScene(scene);
  CHECK(counts.objects == 7u);
  CHECK(counts.triangles == 2u * 2u + 100u + 4u * 2u);
  CHECK(counts.materials == 2u);
  CHECK(counts.textures == 3u);
}

TEST_CASE("Sizes are written in the unit that suits them") {
  CHECK(FormatBytes(0u) == "0 KB");
  CHECK(FormatBytes(512u * 1024u) == "512 KB");
  CHECK(FormatBytes(12u * 1024u * 1024u + 512u * 1024u) == "12.5 MB");
  CHECK(FormatBytes(1280u * 1024u * 1024ull) == "1.25 GB");
}
