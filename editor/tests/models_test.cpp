#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <mosaic/assets/assets.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>
#include <mosaic/physics/components.hpp>

#include "editor_core_fixture.hpp"
#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_viewport/models.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;

class Folder {
public:
  explicit Folder(const char *name) : path(std::filesystem::temp_directory_path() / name) {
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  Folder(const Folder &) = delete;
  Folder &operator=(const Folder &) = delete;
  ~Folder() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
  void Write(const char *name, const char *text) const {
    std::filesystem::create_directories((path / name).parent_path());
    std::ofstream(path / name, std::ios::binary) << text;
  }
  [[nodiscard]] std::string Path(const char *name = "") const {
    return (path / name).generic_string();
  }

  std::filesystem::path path;
};

struct Meshes : test::Editor {
  Meshes() { REQUIRE(types.Register<ecs::MeshAssetComponent>("mesh", "Mesh", "Rendering")); }
  [[nodiscard]] const ecs::MeshAssetComponent &Mesh(EditId id) {
    return World().GetConst<ecs::MeshAssetComponent>(At(id));
  }
};

TEST_CASE("a scene keeps the mesh component and no render handles") {
  const Folder folder("editor_models_scene");
  Meshes editor;
  const EditId id = editor.Create("crate");
  editor.World().Add<ecs::MeshAssetComponent>(
      editor.At(id),
      ecs::MeshAssetComponent{.mesh = "crate.obj", .submesh = 2u, .material = "red.mat.json"});
  editor.World().Add<ecs::RenderMeshRefComponent>(editor.At(id));
  const std::string file = folder.Path("a.scene.json");
  REQUIRE(editor.document.SaveAs(file));
  std::ifstream stream(file, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(stream), {}};
  CHECK(text.find("red.mat.json") != std::string::npos);
  CHECK(text.find("RenderMeshRef") == std::string::npos);
  CHECK(text.find("casts_shadow") != std::string::npos);
  editor.document.New();
  REQUIRE(editor.document.Open(file));
  size_t found = 0u;
  for (auto [entity, mesh] : editor.World().View<const ecs::MeshAssetComponent>()) {
    ++found;
    CHECK(mesh.mesh.path == "crate.obj");
    CHECK(mesh.submesh == 2u);
    CHECK(mesh.material.path == "red.mat.json");
    CHECK_FALSE(editor.World().Has<ecs::RenderMeshRefComponent>(entity));
  }
  CHECK(found == 1u);
}

TEST_CASE("a model with submeshes is created and undone as one step") {
  Meshes editor;
  auto command = MakeModel(editor.ctx, "props/two.obj", {"lower", "upper"}, {1.0f, 0.0f, 2.0f});
  REQUIRE(command);
  editor.Run(std::move(*command));
  const EditId root = editor.selection.Primary();
  const auto children = [&] {
    std::vector<u32> submeshes;
    for (auto [entity, mesh] : editor.World().View<const ecs::MeshAssetComponent>()) {
      const auto *links = editor.World().TryGetConst<ecs::HierarchyComponent>(entity);
      REQUIRE(links != nullptr);
      CHECK(links->parent == editor.At(root));
      submeshes.push_back(mesh.submesh);
    }
    std::ranges::sort(submeshes);
    return submeshes;
  };
  CHECK(editor.World().EntityCount() == 3u);
  CHECK(children() == std::vector<u32>{0u, 1u});
  editor.Undo();
  CHECK(editor.World().EntityCount() == 0u);
  REQUIRE(editor.undo.Redo());
  CHECK(editor.World().EntityCount() == 3u);
  CHECK(editor.selection.Primary() == root);
  CHECK(children() == std::vector<u32>{0u, 1u});
}

TEST_CASE("a material is assigned in one step, and only to an entity with a mesh") {
  Meshes editor;
  const EditId bare = editor.Create("bare");
  CHECK_FALSE(AssignMaterial(editor.ctx, editor.undo, bare, "red.mat.json"));
  auto command = MakeModel(editor.ctx, "crate.obj", {"crate"}, glm::vec3(0.0f));
  REQUIRE(command);
  editor.Run(std::move(*command));
  const EditId id = editor.selection.Primary();
  const size_t before = editor.undo.Position();
  REQUIRE(AssignMaterial(editor.ctx, editor.undo, id, "red.mat.json"));
  CHECK(editor.Mesh(id).material.path == "red.mat.json");
  CHECK(editor.Mesh(id).mesh.path == "crate.obj");
  CHECK(editor.undo.Position() == before + 1u);
  editor.Undo();
  CHECK(editor.Mesh(id).material.path.empty());
}

TEST_CASE("an entity gets a collider from its mesh, and keeps it") {
  Meshes editor;
  REQUIRE(editor.types.Register<ecs::ColliderComponent>("collider", "Collider", "Physics"));
  REQUIRE(editor.types.Register<ecs::RigidbodyComponent>("rigidbody", "Rigidbody", "Physics"));
  REQUIRE(editor.types.Register<ecs::MeshColliderComponent>("mesh_collider", "Mesh Collider",
                                                            "Physics"));
  const Folder folder("editor_models_collider");
  folder.Write("pack/two.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\n"
                               "usemtl a\nf 1 2 3\nusemtl b\nf 1 2 4\nf 1 4 3\n");
  Assets assets;
  REQUIRE(assets.MountDirectory("test.pack", folder.Path("pack"), 0, ""));
  CHECK_FALSE(ReadCollider(assets, {.mesh = "missing.obj"}));
  CHECK_FALSE(ReadCollider(assets, {.mesh = "two.obj", .submesh = 2u}));
  const auto part = ReadCollider(assets, {.mesh = "two.obj", .submesh = 1u});
  REQUIRE(part);
  CHECK(part->vertices.size() == 4u);
  CHECK(part->indices.size() == 6u);
  auto box = ReadCollider(assets, {.mesh = "shape:box"});
  REQUIRE(box);
  CHECK(box->vertices.size() == 8u); // the faces share their corners
  CHECK(box->indices.size() == 36u);

  auto made = MakeModel(editor.ctx, "two.obj", {"two"}, glm::vec3(0.0f));
  REQUIRE(made);
  editor.Run(std::move(*made));
  const EditId id = editor.selection.Primary();
  const auto collider = [&] {
    return editor.World().TryGetConst<ecs::MeshColliderComponent>(editor.At(id));
  };
  const size_t steps = editor.undo.Position();
  auto step = MakeMeshCollider(editor.ctx, id, *part, false);
  REQUIRE(step);
  editor.Run(std::move(*step));
  CHECK(editor.undo.Position() == steps + 1u);
  REQUIRE(collider() != nullptr);
  CHECK(collider()->vertices == part->vertices);
  CHECK(collider()->indices == part->indices);
  CHECK(editor.World().GetConst<ecs::ColliderComponent>(editor.At(id)).shape ==
        ecs::ColliderShape::Mesh);
  CHECK(editor.World().GetConst<ecs::RigidbodyComponent>(editor.At(id)).motion_type ==
        ecs::MotionType::Static);
  editor.Undo();
  CHECK(collider() == nullptr);
  editor.Redo();

  // Deleting, undoing and copying keep the triangles, and so does a file.
  editor.Run(MakeDeleteEntities(editor.ctx, std::array{id}));
  editor.Undo();
  REQUIRE(collider() != nullptr);
  CHECK(collider()->vertices == part->vertices);
  editor.Run(MakeDuplicateEntities(editor.ctx, std::array{id}));
  const ecs::Entity copy = editor.At(editor.selection.Primary());
  CHECK(editor.World().GetConst<ecs::MeshColliderComponent>(copy).indices == part->indices);
  const std::string file = folder.Path("saved.scene.json");
  REQUIRE(editor.document.SaveAs(file));
  REQUIRE(editor.document.Open(file));
  u32 kept = 0u;
  for (const ecs::Entity entity : editor.World().Entities()) {
    const auto *loaded = editor.World().TryGetConst<ecs::MeshColliderComponent>(entity);
    kept += loaded != nullptr && loaded->vertices == part->vertices ? 1u : 0u;
  }
  CHECK(kept == 2u);
}

TEST_CASE("a body that moves gets a convex collider only") {
  Meshes editor;
  REQUIRE(editor.types.Register<ecs::ColliderComponent>("collider", "Collider", "Physics"));
  REQUIRE(editor.types.Register<ecs::RigidbodyComponent>("rigidbody", "Rigidbody", "Physics"));
  REQUIRE(editor.types.Register<ecs::MeshColliderComponent>("mesh_collider", "Mesh Collider",
                                                            "Physics"));
  const EditId id = editor.Create("body");
  editor.World().Add<ecs::RigidbodyComponent>(editor.At(id)).motion_type = ecs::MotionType::Dynamic;
  const Assets none;
  const auto box = ReadCollider(none, {.mesh = "shape:box"});
  REQUIRE(box);
  CHECK_FALSE(MakeMeshCollider(editor.ctx, id, *box, false));
  auto step = MakeMeshCollider(editor.ctx, id, *box, true);
  REQUIRE(step);
  editor.Run(std::move(*step));
  CHECK(editor.World().GetConst<ecs::ColliderComponent>(editor.At(id)).shape ==
        ecs::ColliderShape::ConvexHull);
  CHECK(editor.World().GetConst<ecs::RigidbodyComponent>(editor.At(id)).motion_type ==
        ecs::MotionType::Dynamic);
}

TEST_CASE("a material file is told by its name") {
  CHECK(KindOfPath("a/red.mat.json") == AssetKind::Material);
  CHECK(KindOfPath("a/mat.json") == AssetKind::Other);
}

TEST_CASE("a dropped file lands on the mesh, the ground or the focus point") {
  const EditorCamera camera(glm::vec3(0.0f), glm::radians(35.0f), glm::radians(-30.0f), 8.0f);
  const glm::vec3 hit(1.0f, 2.0f, 3.0f);
  CHECK(DropPoint(camera, {0.5f, 0.5f}, 1.5f, hit) == hit);
  CHECK(glm::distance(DropPoint(camera, {0.5f, 0.5f}, 1.5f, {}), glm::vec3(0.0f)) < 1e-3f);
  const EditorCamera up(glm::vec3(0.0f, 5.0f, 0.0f), 0.0f, glm::radians(40.0f), 4.0f);
  CHECK(DropPoint(up, {0.5f, 0.5f}, 1.5f, {}) == up.FocusPoint());
}

TEST_CASE("the project tells before it remounts, while the old content is still there") {
  const Folder folder("editor_models_project");
  folder.Write("engine/pack.json", R"({"id": "test.engine", "version": "1.0.0"})");
  ProjectManager projects(folder.Path("engine"));
  int told = 0;
  u64 generation = 0u;
  projects.AddBeforeRemount(&told, [&] {
    ++told;
    generation = projects.Generation();
  });
  REQUIRE(projects.Create(folder.Path("a"), "test.a"));
  CHECK(told == 1);
  const std::string root = projects.Root();
  CHECK_FALSE(projects.Open(folder.Path("missing")));
  CHECK(told == 1);
  projects.Close();
  CHECK(told == 2);
  CHECK(generation == projects.Generation() - 1u);
  REQUIRE(projects.Open(root));
  projects.RemoveBeforeRemount(&told);
  projects.Close();
  CHECK(told == 3);
}

TEST_CASE("mesh files are read in the background") {
  REQUIRE(jobsystem::Initialize(2u));
  {
    const Folder folder("editor_models_reads");
    folder.Write("pack/pack.json", R"({"id": "test.pack", "version": "1.0.0"})");
    folder.Write("pack/m.mtl", "newmtl a\nnewmtl b\n");
    folder.Write("pack/two.obj", "mtllib m.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\n"
                                 "usemtl a\nf 1 2 3\nusemtl b\nf 3 2 1\n");
    Assets assets;
    REQUIRE(assets.MountDirectory("test.pack", folder.Path("pack"), 0, ""));
    ModelReads reads;
    reads.Start(assets, "two.obj", glm::vec3(1.0f), 7u);
    reads.Start(assets, "missing.obj", glm::vec3(0.0f), 7u);
    std::vector<ModelRead> done;
    for (int i = 0; i < 1000 && done.size() < 2u; ++i) {
      std::ranges::move(reads.Take(), std::back_inserter(done));
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(done.size() == 2u);
    for (const ModelRead &read : done) {
      CHECK(read.world_revision == 7u);
      if (read.path == "two.obj") {
        REQUIRE(read.parts);
        CHECK(read.parts->size() == 2u);
      } else {
        CHECK_FALSE(read.parts);
      }
    }
    reads.Start(assets, "two.obj", glm::vec3(0.0f), 8u);
    reads.Cancel();
    CHECK(reads.Take().empty());
  }
  jobsystem::Shutdown();
}

} // namespace
