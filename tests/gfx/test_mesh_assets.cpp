#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/mesh_lods.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>
#include <mosaic/rhi/rhi_device.hpp>
#include <mosaic/serialize/type_registry.hpp>
#include <mosaic/serialize/world_serializer.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::gfx_3d;
using ecs::MeshAssetComponent;
using ecs::RenderMeshRefComponent;
using ecs::RuntimeMeshComponent;

[[nodiscard]] RuntimeMesh Triangle(f32 size) {
  return RuntimeMesh({{}, {.px = size}, {.py = size}}, {0u, 1u, 2u});
}

/* Uncompressed 2x1 true-color TGA. */
constexpr std::string_view kTga{"\0\0\2\0\0\0\0\0\0\0\0\0\2\0\1\0\x18\x20\0\0\xff\0\xff\0", 24u};

/* Two primitives with materials of their own. They share four vertices, of which each uses three.
 */
constexpr std::string_view kTwoParts = R"({
  "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
  "buffers": [{"uri": "two.bin", "byteLength": 60}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 48},
                  {"buffer": 0, "byteOffset": 48, "byteLength": 6},
                  {"buffer": 0, "byteOffset": 54, "byteLength": 6}],
  "accessors": [{"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3"},
                {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"},
                {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"}],
  "materials": [{"pbrMetallicRoughness": {"baseColorFactor": [1, 0, 0, 1]}},
                {"pbrMetallicRoughness": {"baseColorFactor": [0, 0, 1, 1]}}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "material": 0},
                             {"attributes": {"POSITION": 0}, "indices": 2, "material": 1}]}]
})";

[[nodiscard]] std::string TwoPartsBin() {
  const f32 positions[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 5, 5, 0};
  const u16 indices[6] = {0, 1, 2, 1, 3, 2};
  std::string bin(60u, '\0');
  std::memcpy(bin.data(), positions, sizeof(positions));
  std::memcpy(bin.data() + sizeof(positions), indices, sizeof(indices));
  return bin;
}

struct Rig {
  std::filesystem::path root;
  std::unique_ptr<rhi::RhiDevice> device;
  GpuScene scene;
  Assets content;
  std::unique_ptr<MeshAssets> meshes;
  ecs::World world;

  Rig() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root = std::filesystem::temp_directory_path() / ("mosaic_mesh_assets_" + std::to_string(stamp));
    Write("base/models/two.gltf", kTwoParts);
    Write("base/models/two.bin", TwoPartsBin());
    Write("base/textures/a.tga", kTga);
    Write("base/materials/a.json",
          R"({"base_color": [0, 1, 0, 1], "roughness": 0.25, "albedo_map": "textures/a.tga"})");
    REQUIRE(content.MountDirectory("base", (root / "base").string()).has_value());

    auto created = rhi::RhiDevice::Create({});
    if (!created) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(created.has_value(),
                      "Null RHI RhiDevice::Create failed: ", created.error().message);
#else
      MESSAGE("Skipping MeshAssets test (no RHI device): ", created.error().message);
      return;
#endif
    }
    device = std::move(*created);
    auto loader = MeshAssets::Create(*device, scene, content);
    REQUIRE(loader.has_value());
    meshes = std::make_unique<MeshAssets>(std::move(*loader));
  }
  Rig(const Rig &) = delete;
  Rig &operator=(const Rig &) = delete;
  ~Rig() {
    meshes.reset();
    scene.DestroyAll();
    device.reset();
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
  }

  void Write(const std::string &name, std::string_view text) const {
    const std::filesystem::path path = root / name;
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
  }

  /* A square of 64 by 64 cells with low bumps. */
  void WriteBumps(const std::string &name) const {
    constexpr u32 kCells = 64u;
    std::vector<f32> positions;
    std::vector<u32> indices;
    for (u32 y = 0u; y <= kCells; ++y) {
      for (u32 x = 0u; x <= kCells; ++x) {
        const f32 u = static_cast<f32>(x) / kCells;
        const f32 v = static_cast<f32>(y) / kCells;
        positions.insert(positions.end(), {u, 0.02f * std::sin(9.0f * u) * std::cos(7.0f * v), v});
        if (x < kCells && y < kCells) {
          const u32 at = y * (kCells + 1u) + x;
          const u32 below = at + kCells + 1u;
          indices.insert(indices.end(), {at, below, at + 1u, at + 1u, below, below + 1u});
        }
      }
    }
    const size_t vertex_bytes = positions.size() * sizeof(f32);
    const size_t index_bytes = indices.size() * sizeof(u32);
    std::string bin(vertex_bytes + index_bytes, '\0');
    std::memcpy(bin.data(), positions.data(), vertex_bytes);
    std::memcpy(bin.data() + vertex_bytes, indices.data(), index_bytes);
    Write(name + ".bin", bin);
    const std::string file = std::filesystem::path(name).filename().string();
    Write(name, R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
      "nodes": [{"mesh": 0}], "meshes": [{"primitives": [{"attributes": {"POSITION": 0},
      "indices": 1}]}], "buffers": [{"uri": ")" +
                    file + R"(.bin", "byteLength": )" + std::to_string(bin.size()) +
                    R"(}], "bufferViews": [{"buffer": 0, "byteLength": )" +
                    std::to_string(vertex_bytes) + R"(}, {"buffer": 0, "byteOffset": )" +
                    std::to_string(vertex_bytes) + R"(, "byteLength": )" +
                    std::to_string(index_bytes) +
                    R"(}], "accessors": [{"bufferView": 0, "componentType": 5126, "count": )" +
                    std::to_string(positions.size() / 3u) +
                    R"(, "type": "VEC3"}, {"bufferView": 1, "componentType": 5125, "count": )" +
                    std::to_string(indices.size()) + R"(, "type": "SCALAR"}]})");
  }

  /* Updates until nothing is loading any more. */
  void Settle() {
    for (int i = 0; i < 5000; ++i) {
      REQUIRE(meshes->Update(world).has_value());
      if (meshes->PendingCount() == 0u) {
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    FAIL("Assets are still loading");
  }

  [[nodiscard]] ecs::Entity Spawn(MeshAssetComponent component) {
    const ecs::Entity entity = world.Create();
    world.Add<MeshAssetComponent>(entity, std::move(component));
    return entity;
  }
  [[nodiscard]] const RenderMeshRefComponent *Ref(ecs::Entity entity) const {
    return world.TryGetConst<RenderMeshRefComponent>(entity);
  }
  [[nodiscard]] const GpuMesh &Mesh(ecs::Entity entity) const {
    REQUIRE(Ref(entity) != nullptr);
    const GpuMesh *mesh = scene.GetMesh(Ref(entity)->mesh);
    REQUIRE(mesh != nullptr);
    return *mesh;
  }
  [[nodiscard]] const GpuMaterial &Material(ecs::Entity entity) const {
    REQUIRE(Ref(entity) != nullptr);
    const GpuMaterial *material = scene.GetMaterial(Ref(entity)->material);
    REQUIRE(material != nullptr);
    return *material;
  }
};

} /* namespace */

TEST_SUITE("MeshAssets") {

  TEST_CASE("Entities get the meshes and materials they name") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    const ecs::Entity box = rig.Spawn({.mesh = "shape:box", .casts_shadow = false});
    const ecs::Entity first = rig.Spawn({.mesh = "models/two.gltf"});
    const ecs::Entity second = rig.Spawn({.mesh = "models/two.gltf", .submesh = 1u});
    const ecs::Entity painted =
        rig.Spawn({.mesh = "models/two.gltf", .material = "materials/a.json", .layer_mask = 2u});
    rig.Settle();

    CHECK(rig.Mesh(box).aabb_min == glm::vec3(-0.5f));
    CHECK(rig.Mesh(box).aabb_max == glm::vec3(0.5f));
    CHECK_FALSE(rig.Ref(box)->casts_shadow);
    /* Each part holds only its own vertices, so its bounds are its own as well. */
    CHECK(rig.Mesh(first).vertex_count == 3u);
    CHECK(rig.Mesh(first).aabb_max == glm::vec3(1.0f, 1.0f, 0.0f));
    CHECK(rig.Mesh(second).aabb_max == glm::vec3(5.0f, 5.0f, 0.0f));
    CHECK(rig.Material(first).base_color == glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
    CHECK(rig.Material(second).base_color == glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));

    CHECK(rig.Ref(painted)->mesh == rig.Ref(first)->mesh);
    CHECK(rig.Ref(painted)->layer_mask == 2u);
    CHECK(rig.Material(painted).base_color == glm::vec4(0.0f, 1.0f, 0.0f, 1.0f));
    CHECK(rig.Material(painted).roughness == 0.25f);
    CHECK(rig.Material(painted).albedo_bindless != 0u);
    CHECK(rig.Material(painted).sampler_bindless != 0u);
    CHECK(EcsRenderSync::SubmitRenderables(rig.world, rig.scene) == 4u);
  }

  TEST_CASE("A binding follows its component") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    const ecs::Entity entity = rig.Spawn({.mesh = "shape:box"});
    rig.Settle();
    const MeshHandle box = rig.Ref(entity)->mesh;

    /* The box stays until the sphere is there. */
    rig.world.Get<MeshAssetComponent>(entity).mesh.path = "shape:sphere";
    rig.world.Get<MeshAssetComponent>(entity).visible = false;
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    REQUIRE(rig.Ref(entity) != nullptr);
    rig.Settle();
    CHECK(rig.Ref(entity)->mesh != box);
    CHECK_FALSE(rig.Ref(entity)->visible);

    rig.world.Remove<MeshAssetComponent>(entity);
    rig.Settle();
    CHECK(rig.Ref(entity) == nullptr);

    /* What someone else put there is left alone. */
    const ecs::Entity other = rig.world.Create();
    rig.world.Add<RenderMeshRefComponent>(other, RenderMeshRefComponent{.mesh = {900u, 1u}});
    rig.Settle();
    CHECK(rig.Ref(other) != nullptr);
  }

  TEST_CASE("Files that do not load are reported and draw nothing") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    rig.Write("base/materials/new.json", R"({"schema_version": 2})");
    rig.Write("base/materials/lost.json", R"({"albedo_map": "textures/none.png"})");
    const ecs::Entity missing = rig.Spawn({.mesh = "models/none.glb"});
    const ecs::Entity shape = rig.Spawn({.mesh = "shape:cone"});
    const ecs::Entity part = rig.Spawn({.mesh = "models/two.gltf", .submesh = 2u});
    const ecs::Entity unnamed = rig.Spawn({});
    const ecs::Entity newer = rig.Spawn({.mesh = "shape:box", .material = "materials/new.json"});
    const ecs::Entity lost = rig.Spawn({.mesh = "shape:box", .material = "materials/lost.json"});
    rig.Settle();
    for (const ecs::Entity entity : {missing, shape, part, unnamed}) {
      CHECK(rig.Ref(entity) == nullptr);
    }
    CHECK(rig.meshes->LoadError("models/none.glb") != nullptr);
    CHECK(rig.meshes->LoadError("shape:cone") != nullptr);
    CHECK(rig.meshes->LoadError("models/two.gltf") == nullptr);
    /* A mesh whose material is missing is still worth seeing. */
    CHECK(rig.Material(newer).base_color == glm::vec4(1.0f));
    CHECK(rig.meshes->LoadError("materials/new.json") != nullptr);
    CHECK(rig.Material(lost).albedo_bindless == 0u);
    CHECK(rig.meshes->LoadError("textures/none.png") != nullptr);
  }

  TEST_CASE("Reload replaces files in use and keeps them when the new version is broken") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    const ecs::Entity entity =
        rig.Spawn({.mesh = "models/two.gltf", .material = "materials/a.json"});
    rig.Settle();
    const MeshHandle before = rig.Ref(entity)->mesh;
    const u32 texture = rig.Material(entity).albedo_bindless;

    std::string blue(kTwoParts);
    blue.replace(blue.find("[1, 0, 0, 1]"), 12u, "[0, 0, 0, 1]");
    rig.Write("base/models/two.gltf", blue);
    rig.Write("base/materials/a.json", R"({"metallic": 1, "albedo_map": "textures/a.tga"})");
    rig.meshes->Reload("models/two.gltf");
    rig.meshes->Reload("materials/a.json");
    rig.meshes->Reload("models/unused.glb");
    rig.Settle();
    CHECK(rig.Ref(entity)->mesh != before);
    CHECK(rig.scene.GetMesh(before) == nullptr);
    CHECK(rig.Material(entity).metallic == 1.0f);
    CHECK(rig.Material(entity).albedo_bindless == texture);

    const MeshHandle current = rig.Ref(entity)->mesh;
    rig.Write("base/models/two.gltf", "{");
    rig.Write("base/materials/a.json", R"({"metallic": "high"})");
    rig.Write("base/textures/a.tga", "not an image");
    for (const char *path : {"models/two.gltf", "materials/a.json", "textures/a.tga"}) {
      rig.meshes->Reload(path);
    }
    rig.Settle();
    CHECK(rig.Ref(entity)->mesh == current);
    CHECK(rig.Material(entity).metallic == 1.0f);
    CHECK(rig.Material(entity).albedo_bindless == texture);
    for (const char *path : {"models/two.gltf", "materials/a.json", "textures/a.tga"}) {
      CHECK(rig.meshes->LoadError(path) != nullptr);
    }
  }

  TEST_CASE("A material can be shown with values its file does not have") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    const ecs::Entity entity = rig.Spawn({.mesh = "shape:box", .material = "materials/a.json"});
    REQUIRE(rig.meshes->SetMaterial("materials/a.json", {.metallic = 0.5f}).has_value());
    rig.Settle();
    CHECK(rig.Material(entity).metallic == 0.5f);
    CHECK(rig.Material(entity).albedo_bindless == 0u);
    rig.meshes->Reload("materials/a.json");
    rig.Settle();
    CHECK(rig.Material(entity).metallic == 0.0f);
    CHECK(rig.Material(entity).albedo_bindless != 0u);
  }

  TEST_CASE("Geometry made at run time is drawn, shared, replaced and released") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    const RuntimeMesh small = Triangle(1.0f);
    const ecs::Entity first = rig.Spawn({.material = "materials/a.json"});
    const ecs::Entity second = rig.Spawn({.casts_shadow = false});
    rig.world.Add<RuntimeMeshComponent>(first, RuntimeMeshComponent{small});
    rig.world.Add<RuntimeMeshComponent>(second, RuntimeMeshComponent{small});
    rig.Settle();
    const MeshHandle shared = rig.Ref(first)->mesh;
    CHECK(rig.Ref(second)->mesh == shared);
    CHECK(rig.Mesh(first).aabb_max == glm::vec3(1.0f, 1.0f, 0.0f));
    CHECK(rig.Material(first).roughness == 0.25f);
    CHECK(rig.Material(second).base_color == glm::vec4(1.0f));
    CHECK_FALSE(rig.Ref(second)->casts_shadow);

    rig.world.Get<RuntimeMeshComponent>(first).mesh = Triangle(3.0f);
    rig.Settle();
    CHECK(rig.Mesh(first).aabb_max == glm::vec3(3.0f, 3.0f, 0.0f));
    CHECK(rig.Ref(second)->mesh == shared);

    /* The last entity to have it takes it along. */
    rig.world.Destroy(second);
    rig.Settle();
    CHECK(rig.scene.GetMesh(shared) == nullptr);

    /* Without the component the entity is drawn with its file again. */
    const MeshHandle large = rig.Ref(first)->mesh;
    rig.world.Get<MeshAssetComponent>(first).mesh.path = "shape:box";
    rig.world.Remove<RuntimeMeshComponent>(first);
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    REQUIRE(rig.Ref(first) != nullptr);
    CHECK(rig.scene.GetMesh(rig.Ref(first)->mesh) != nullptr);
    rig.Settle();
    CHECK(rig.Mesh(first).aabb_max == glm::vec3(0.5f));
    CHECK(rig.scene.GetMesh(large) == nullptr);

    /* Clear forgets the GPU's copy only. */
    rig.world.Add<RuntimeMeshComponent>(first, RuntimeMeshComponent{small});
    rig.Settle();
    rig.meshes->Clear();
    rig.Settle();
    CHECK(rig.Mesh(first).aabb_max == glm::vec3(1.0f, 1.0f, 0.0f));
  }

  TEST_CASE("Run time geometry with nothing to draw or a bad index draws nothing") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    const ecs::Entity entity = rig.Spawn({.mesh = "shape:box"});
    rig.world.Add<RuntimeMeshComponent>(entity, RuntimeMeshComponent{Triangle(1.0f)});
    rig.Settle();
    REQUIRE(rig.Ref(entity) != nullptr);
    const std::vector<assets::MeshVertex> corners(3u);
    for (const RuntimeMesh &mesh :
         {RuntimeMesh{}, RuntimeMesh({}, {}), RuntimeMesh(corners, {0u, 1u, 3u}),
          RuntimeMesh(corners, {0u, 1u})}) {
      rig.world.Get<RuntimeMeshComponent>(entity).mesh = mesh;
      rig.Settle();
      CHECK(rig.Ref(entity) == nullptr);
    }
    rig.world.Get<RuntimeMeshComponent>(entity).mesh = Triangle(2.0f);
    rig.Settle();
    CHECK(rig.Mesh(entity).aabb_max == glm::vec3(2.0f, 2.0f, 0.0f));
  }

  TEST_CASE("Run time geometry over the limit of an Update waits, and what it replaces stays") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    rig.meshes.reset();
    auto loader =
        MeshAssets::Create(*rig.device, rig.scene, rig.content, {.upload_bytes_per_update = 1u});
    REQUIRE(loader.has_value());
    rig.meshes = std::make_unique<MeshAssets>(std::move(*loader));
    std::vector<ecs::Entity> entities;
    for (int i = 0; i < 3; ++i) {
      entities.push_back(rig.Spawn({}));
      rig.world.Add<RuntimeMeshComponent>(entities.back(), RuntimeMeshComponent{Triangle(1.0f)});
    }
    const auto drawn = [&](f32 size) {
      return std::ranges::count_if(entities, [&](ecs::Entity entity) {
        return rig.Ref(entity) != nullptr && rig.Mesh(entity).aabb_max.x == size;
      });
    };
    for (int i = 1; i <= 3; ++i) {
      REQUIRE(rig.meshes->Update(rig.world).has_value());
      CHECK(drawn(1.0f) == i);
    }
    for (const ecs::Entity entity : entities) {
      rig.world.Get<RuntimeMeshComponent>(entity).mesh = Triangle(2.0f);
    }
    for (int i = 1; i <= 3; ++i) {
      REQUIRE(rig.meshes->Update(rig.world).has_value());
      CHECK(drawn(2.0f) == i);
      CHECK(drawn(1.0f) == 3 - i);
    }
  }

  TEST_CASE("Unload and Clear release what is loaded") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    const ecs::Entity kept = rig.Spawn({.mesh = "shape:box", .material = "materials/a.json"});
    const ecs::Entity gone = rig.Spawn({.mesh = "models/two.gltf"});
    rig.Settle();
    const MeshHandle box = rig.Ref(kept)->mesh;
    const MeshHandle model = rig.Ref(gone)->mesh;
    rig.world.Destroy(gone);
    rig.meshes->Unload(rig.world);
    CHECK(rig.scene.GetMesh(box) != nullptr);
    CHECK(rig.scene.GetMesh(model) == nullptr);
    CHECK(rig.Material(kept).albedo_bindless != 0u);

    /* Also while files are being read. */
    (void)rig.Spawn({.mesh = "models/two.gltf"});
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    rig.meshes->Clear();
    CHECK(rig.meshes->PendingCount() == 0u);
    CHECK(rig.scene.GetMesh(box) == nullptr);
    rig.Settle();
    CHECK(rig.Mesh(kept).index_count > 0u);
    CHECK(EcsRenderSync::SubmitRenderables(rig.world, rig.scene) == 2u);
  }

  TEST_CASE("A detailed file is drawn with levels of detail, which can be turned off") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    rig.WriteBumps("base/models/bumps.gltf");
    const ecs::Entity bumps = rig.Spawn({.mesh = "models/bumps.gltf"});
    const ecs::Entity plain = rig.Spawn({.mesh = "models/two.gltf"});
    rig.Settle();
    assets::LoadedMesh probe = assets::MakeSphereMesh(1.0f, 64u, 48u);
    const bool can_simplify = !assets::AppendMeshLods(probe).empty();
    const std::span<const MeshLod> lods = rig.scene.MeshLods(rig.Ref(bumps)->mesh);
    CHECK(lods.size() >= (can_simplify ? 2u : 0u));
    CHECK(rig.Mesh(bumps).index_count == 64u * 64u * 6u);
    CHECK(rig.scene.MeshLods(rig.Ref(plain)->mesh).empty());

    rig.meshes.reset();
    auto loader = MeshAssets::Create(*rig.device, rig.scene, rig.content, {.generate_lods = false});
    REQUIRE(loader.has_value());
    rig.meshes = std::make_unique<MeshAssets>(std::move(*loader));
    rig.Settle();
    CHECK(rig.Mesh(bumps).index_count == 64u * 64u * 6u);
    CHECK(rig.scene.MeshLods(rig.Ref(bumps)->mesh).empty());
  }

  TEST_CASE("Only what changed is bound again, and nothing that changed is missed") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    const ecs::Entity entity = rig.Spawn({.mesh = "shape:box"});
    const ecs::Entity still = rig.Spawn({.mesh = "models/two.gltf"});
    rig.Settle();
    const MeshHandle box = rig.Ref(entity)->mesh;
    const u32 bound = rig.world.CurrentTick();
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    CHECK_FALSE(rig.world.IsChanged<RenderMeshRefComponent>(still, bound - 1u));

    /* Right after an Update, with nobody else advancing the tick. */
    rig.world.Get<MeshAssetComponent>(entity).visible = false;
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    CHECK_FALSE(rig.Ref(entity)->visible);

    /* What others do to the result is put right. */
    rig.world.Get<RenderMeshRefComponent>(entity).mesh = {};
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    CHECK(rig.Ref(entity)->mesh == box);
    rig.world.Remove<RenderMeshRefComponent>(entity);
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    REQUIRE(rig.Ref(entity) != nullptr);
    CHECK(rig.Ref(entity)->mesh == box);

    /* An entity that changes its mind while a file loads, and one that is destroyed. */
    const ecs::Entity gone = rig.Spawn({.mesh = "shape:box"});
    rig.Settle();
    rig.world.Get<MeshAssetComponent>(entity).mesh.path = "shape:sphere";
    rig.world.Get<MeshAssetComponent>(gone).mesh.path = "shape:cylinder";
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    rig.world.Destroy(gone);
    rig.world.Get<MeshAssetComponent>(entity).mesh.path = "shape:box";
    rig.Settle();
    CHECK(rig.Ref(entity)->mesh == box);

    /* Two worlds in turn. */
    ecs::World other;
    const ecs::Entity there = other.Create();
    other.Add<MeshAssetComponent>(there, MeshAssetComponent{.mesh = "shape:box"});
    REQUIRE(rig.meshes->Update(other).has_value());
    REQUIRE(other.TryGetConst<RenderMeshRefComponent>(there) != nullptr);
    rig.world.Get<MeshAssetComponent>(entity).layer_mask = 4u;
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    CHECK(rig.Ref(entity)->layer_mask == 4u);
  }

  TEST_CASE("A world loaded from a blob is drawn like the one that was saved") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    serialize::TypeRegistry registry;
    REQUIRE(registry.Register<MeshAssetComponent>("mesh_asset", "Mesh", "Rendering").has_value());
    (void)rig.Spawn({.mesh = "models/two.gltf", .submesh = 1u, .material = "materials/a.json"});
    rig.Settle();
    std::vector<u8> blob;
    serialize::SaveWorldToBlob(rig.world, registry, blob);

    rig.world = ecs::World{};
    REQUIRE(serialize::LoadWorldFromBlob(rig.world, registry, blob).has_value());
    REQUIRE(rig.meshes->Update(rig.world).has_value());
    u32 found = 0u;
    for (auto [entity, component] : rig.world.View<const MeshAssetComponent>()) {
      ++found;
      CHECK(component.submesh == 1u);
      CHECK(rig.Material(entity).roughness == 0.25f);
    }
    CHECK(found == 1u);
  }

  TEST_CASE("Material files keep every field and accept patches") {
    const MaterialAsset material{.base_color = {0.1f, 0.2f, 0.3f, 0.4f},
                                 .metallic = 0.6f,
                                 .emissive_strength = 2.0f,
                                 .normal_map = "textures/n.ktx2",
                                 .blend_mode = gfx::MaterialBlendMode::AlphaBlend,
                                 .double_sided = true,
                                 .parallax_scale = 0.05f};
    const auto json = WriteMaterialAsset(material);
    REQUIRE(json.has_value());
    const auto read = ReadMaterialAsset(json->View(), "test");
    REQUIRE(read.has_value());
    CHECK(*read == material);

    Rig rig;
    rig.Write("mod/materials/a.json", R"({"roughness": 0.75, "albedo_map": null})");
    REQUIRE(rig.content.MountDirectory("mod", (rig.root / "mod").string(), 10).has_value());
    const auto patched = LoadMaterialAsset(rig.content, "materials/a.json");
    REQUIRE(patched.has_value());
    CHECK(patched->base_color == glm::vec4(0.0f, 1.0f, 0.0f, 1.0f));
    CHECK(patched->roughness == 0.75f);
    CHECK(patched->albedo_map.empty());
  }
}
