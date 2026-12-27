#include <doctest.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <mosaic/assets/assets.hpp>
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
