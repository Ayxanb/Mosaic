#include <doctest.h>

#include <array>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/assets/mesh_lods.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::gfx_3d;
using assets::LoadedMesh;
using assets::MeshLodRange;

/* A square of 2 units with the indices of three levels behind each other: 12, 6 and 3. */
[[nodiscard]] LoadedMesh Square() {
  LoadedMesh mesh;
  mesh.vertices = {{.px = -1.0f, .py = -1.0f},
                   {.px = 1.0f, .py = -1.0f},
                   {.px = 1.0f, .py = 1.0f},
                   {.px = -1.0f, .py = 1.0f}};
  mesh.indices = {0u, 1u, 2u, 0u, 2u, 3u, 0u, 1u, 3u, 1u, 2u, 3u, // full
                  0u, 1u, 2u, 0u, 2u, 3u,                         // half
                  0u, 1u, 2u};
  return mesh;
}
constexpr std::array<MeshLodRange, 3> kLevels{
    {{.first_index = 0u, .index_count = 12u},
     {.first_index = 12u, .index_count = 6u, .error = 0.01f},
     {.first_index = 18u, .index_count = 3u, .error = 0.1f}}};

[[nodiscard]] std::unique_ptr<rhi::RhiDevice> MakeDevice() {
  auto created = rhi::RhiDevice::Create({});
  if (!created) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
    REQUIRE_MESSAGE(created.has_value(),
                    "Null RHI RhiDevice::Create failed: ", created.error().message);
#else
    MESSAGE("Skipping: no RHI device: ", created.error().message);
#endif
    return nullptr;
  }
  return std::move(*created);
}

[[nodiscard]] const RenderObject &SubmitOne(GpuScene &scene, const RenderObject &object) {
  scene.ClearQueue();
  scene.Submit(object);
  REQUIRE(scene.Queue().size() == 1u);
  return scene.Queue().front();
}

/* The mesh an object of this mesh is drawn with from a distance, with a view of 90 degrees. */
[[nodiscard]] MeshHandle DrawnFrom(GpuScene &scene, MeshHandle mesh, f32 distance) {
  return SelectLodMesh(SubmitOne(scene, {.mesh = mesh}), scene, {0.0f, 0.0f, distance},
                       glm::half_pi<f32>());
}

} /* namespace */

TEST_SUITE("MeshLods") {

  TEST_CASE("Objects get the levels of their mesh") {
    const auto device = MakeDevice();
    if (!device) {
      return;
    }
    GpuScene scene;
    const auto uploaded = scene.UploadMesh(*device, Square());
    REQUIRE(uploaded.has_value());
    const MeshHandle mesh = *uploaded;
    CHECK(scene.MeshLods(mesh).empty());
    CHECK(SubmitOne(scene, {.mesh = mesh}).lod_count == 0u);

    REQUIRE(scene.SetMeshLods(mesh, kLevels).has_value());
    const std::span<const MeshLod> lods = scene.MeshLods(mesh);
    REQUIRE(lods.size() == 3u);
    CHECK(lods[0].mesh == mesh);
    const std::array<MeshHandle, 3> levels{lods[0].mesh, lods[1].mesh, lods[2].mesh};
    for (size_t i = 0u; i < levels.size(); ++i) {
      const GpuMesh *level = scene.GetMesh(levels[i]);
      REQUIRE(level != nullptr);
      CHECK(level->first_index == kLevels[i].first_index);
      CHECK(level->index_count == kLevels[i].index_count);
      CHECK(level->vertex_buffer == scene.GetMesh(mesh)->vertex_buffer);
      CHECK(level->index_buffer == scene.GetMesh(mesh)->index_buffer);
      CHECK(level->aabb_max == glm::vec3(1.0f, 1.0f, 0.0f));
    }
    CHECK(SubmitOne(scene, {.mesh = mesh}).lod_count == 3u);

    /* The errors of 0.01 and 0.1 units are a pixel large at 540 * error units away. */
    CHECK(DrawnFrom(scene, mesh, 5.0f) == levels[0]);
    CHECK(DrawnFrom(scene, mesh, 6.0f) == levels[1]);
    CHECK(DrawnFrom(scene, mesh, 53.0f) == levels[1]);
    CHECK(DrawnFrom(scene, mesh, 55.0f) == levels[2]);

    /* Levels that the object brings itself count more. */
    RenderObject own{.mesh = mesh};
    own.lods[0] = {.mesh = levels[2]};
    own.lod_count = 1u;
    CHECK(SubmitOne(scene, own).lod_count == 1u);
    CHECK(scene.Queue().front().lods[0].mesh == levels[2]);

    /* Other levels replace them, and none brings all indices back. */
    REQUIRE(scene.SetMeshLods(mesh, std::span(kLevels).first(2u)).has_value());
    CHECK(scene.MeshLods(mesh).size() == 2u);
    CHECK(scene.GetMesh(levels[2]) == nullptr);
    REQUIRE(scene.SetMeshLods(mesh, {}).has_value());
    CHECK(scene.MeshLods(mesh).empty());
    CHECK(scene.GetMesh(mesh)->index_count == 21u);
    scene.DestroyAll(*device);
  }

  TEST_CASE("Levels that do not fit the mesh are refused") {
    const auto device = MakeDevice();
    if (!device) {
      return;
    }
    GpuScene scene;
    const auto mesh = scene.UploadMesh(*device, Square());
    REQUIRE(mesh.has_value());
    REQUIRE(scene.SetMeshLods(*mesh, kLevels).has_value());
    const MeshHandle level = scene.MeshLods(*mesh)[1].mesh;

    using Levels = std::vector<MeshLodRange>;
    for (const Levels &bad : {
             Levels{{.first_index = 3u, .index_count = 3u}},
             Levels{{.index_count = 0u}},
             Levels{{.index_count = 22u}},
             Levels{{.index_count = 12u}, {.first_index = 21u, .index_count = 1u}},
             Levels{{.index_count = 12u}, {.first_index = 12u, .index_count = U32_MAX}},
             Levels{{.index_count = 12u, .error = 1.0f}, {.first_index = 12u, .index_count = 6u}},
             Levels(5u, MeshLodRange{.index_count = 3u}),
         }) {
      CHECK_FALSE(scene.SetMeshLods(*mesh, bad).has_value());
    }
    CHECK(scene.MeshLods(*mesh).size() == 3u);
    CHECK_FALSE(scene.SetMeshLods({}, kLevels).has_value());

    /* A level changes and goes only with its mesh. */
    CHECK_FALSE(scene.SetMeshLods(level, {}).has_value());
    CHECK_FALSE(scene.DestroyMesh(*device, level).has_value());
    CHECK_FALSE(
        scene.UpdateMeshDynamic(*device, level, Square().vertices, Square().indices).has_value());
    CHECK(scene.GetMesh(level) != nullptr);
    scene.DestroyAll(*device);
  }

  TEST_CASE("Levels go with their mesh and with its geometry") {
    const auto device = MakeDevice();
    if (!device) {
      return;
    }
    GpuScene scene;
    const auto kept = scene.UploadMesh(*device, Square());
    const auto gone = scene.UploadMesh(*device, Square());
    REQUIRE(kept.has_value());
    REQUIRE(gone.has_value());
    REQUIRE(scene.SetMeshLods(*kept, kLevels).has_value());
    REQUIRE(scene.SetMeshLods(*gone, kLevels).has_value());
    const MeshHandle level = scene.MeshLods(*gone)[1].mesh;
    REQUIRE(scene.DestroyMesh(*device, *gone).has_value());
    CHECK(scene.GetMesh(*gone) == nullptr);
    CHECK(scene.GetMesh(level) == nullptr);
    CHECK(scene.MeshLods(*gone).empty());
    CHECK(scene.MeshLods(*kept).size() == 3u);

    /* Moved vertices keep the levels, which get the new bounds as well. */
    LoadedMesh larger = Square();
    for (assets::MeshVertex &vertex : larger.vertices) {
      vertex.px *= 3.0f;
    }
    REQUIRE(scene.UpdateMeshVertices(*device, *kept, larger.vertices).has_value());
    REQUIRE(scene.MeshLods(*kept).size() == 3u);
    CHECK(scene.GetMesh(scene.MeshLods(*kept)[2].mesh)->aabb_max.x == 3.0f);

    /* The scene can be moved with them. */
    GpuScene moved = std::move(scene);
    CHECK(moved.MeshLods(*kept).size() == 3u);

    REQUIRE(moved.UpdateMeshDynamic(*device, *kept, larger.vertices, larger.indices).has_value());
    CHECK(moved.MeshLods(*kept).empty());
    CHECK(moved.GetMesh(*kept)->index_count == 21u);
    moved.DestroyAll(*device);
    CHECK(moved.MeshLods(*kept).empty());
  }

  TEST_CASE("Levels in the shared buffers follow them and give their memory back once") {
    const auto device = MakeDevice();
    if (!device) {
      return;
    }
    GpuScene scene;
    REQUIRE(scene
                .EnableMegaBuffer(*device, {.initial_vertex_capacity = 8u,
                                            .initial_index_capacity = 42u,
                                            .memory = rhi::MemoryAccess::Upload})
                .has_value());
    const auto first = scene.UploadMesh(*device, Square());
    const auto second = scene.UploadMesh(*device, Square());
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    REQUIRE(scene.SetMeshLods(*second, kLevels).has_value());
    const MeshHandle level = scene.MeshLods(*second)[1].mesh;
    const u32 begin = scene.GetMesh(*second)->first_index;
    CHECK(scene.GetMesh(level)->first_index == begin + 12u);

    /* Growing moves everything into other buffers. */
    const auto third = scene.UploadMesh(*device, Square());
    REQUIRE(third.has_value());
    CHECK(scene.MegaIndexCapacity() > 42u);
    CHECK(scene.GetMesh(level)->index_buffer == scene.MegaIndexBuffer().handle);
    CHECK(scene.GetMesh(level)->vertex_buffer == scene.MegaVertexBuffer().handle);

    /* The memory of all levels is free again, and that of others is not. */
    const u32 capacity = scene.MegaIndexCapacity();
    CHECK(scene.MegaIndexUsed() == 63u);
    REQUIRE(scene.DestroyMesh(*device, *second).has_value());
    CHECK(scene.MegaIndexUsed() == 42u);
    const auto again = scene.UploadMesh(*device, Square());
    REQUIRE(again.has_value());
    CHECK(scene.MegaIndexUsed() == 63u);
    CHECK(scene.MegaIndexCapacity() == capacity);
    CHECK(scene.GetMesh(*again)->first_index != scene.GetMesh(*first)->first_index);
    CHECK(scene.GetMesh(*again)->first_index != scene.GetMesh(*third)->first_index);
    scene.DestroyAll(*device);
  }
}
