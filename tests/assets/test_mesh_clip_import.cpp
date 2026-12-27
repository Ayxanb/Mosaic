#include <doctest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/mesh_loader.hpp>
#if defined(MOSAIC_ENABLE_GFX)
#include <mosaic/gfx/frame_capture.hpp>
#endif

TEST_CASE("Source-format animation clips load from a mounted pack like meshes do") {
  using namespace mosaic;
  const auto dir = std::filesystem::path(MOSAIC_TEST_SOURCE_ROOT) / "tests" / "data" / "mixamo";
  Assets assets;
  REQUIRE(assets.MountDirectory("mixamo", dir.string()).has_value());

  const auto mesh = assets::LoadMesh(assets, "character.fbx");
  if (!mesh && mesh.error().category == ErrorCategory::UnsupportedFormat) {
    return; /* built without the source importers */
  }
  REQUIRE(mesh.has_value());
  REQUIRE(mesh->skeleton.has_value());

  const auto clips = assets::LoadAnimationClips(assets, "walk.fbx", *mesh->skeleton);
  REQUIRE_MESSAGE(clips.has_value(), (clips ? "" : clips.error().message));
  CHECK_FALSE(clips->front().tracks.empty());
}

#if defined(MOSAIC_ENABLE_GFX)
TEST_CASE("Materials of an .obj come from the files beside it") {
  using namespace mosaic;
  const auto root = std::filesystem::temp_directory_path() / "mosaic_obj_materials";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "models");
  std::filesystem::create_directories(root / "textures");
  const auto write = [&](const char *name, std::string_view text) {
    std::ofstream(root / name, std::ios::binary) << text;
  };
  write("models/part.obj", "mtllib part.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\n"
                           "usemtl red\nf 1/1 2/2 3/3\nusemtl painted\nf 1/1 3/3 2/2\n");
  write("models/part.mtl", "newmtl red\nKd 1 0 0\nnewmtl painted\nKd 1 1 1\n"
                           "map_Kd C:\\work\\paint.png\nmap_Bump ../textures/bumps.png\n"
                           "newmtl outside\nmap_Kd ../../../paint_outside.png\n");
  const auto image = [&](const char *name, u32 width, std::vector<u8> pixels) {
    REQUIRE(gfx::WritePng((root / name).string(), {.format = rhi::Format::R8G8B8A8_UNORM,
                                                   .width = width,
                                                   .height = 1u,
                                                   .pixels = std::move(pixels)}));
  };
  image("models/paint.png", 2u, {0u, 0u, 255u, 255u, 0u, 255u, 0u, 255u});
  image("textures/bumps.png", 1u, {90u, 90u, 90u, 255u});

  Assets assets;
  REQUIRE(assets.MountDirectory("project", root.string()).has_value());
  const auto check = [](const Result<assets::LoadedMesh> &mesh) {
    REQUIRE_MESSAGE(mesh.has_value(), (mesh ? "" : mesh.error().message));
    const auto named = [&](std::string_view name) -> const assets::ImportedMaterial & {
      const auto found = std::ranges::find(mesh->materials, name, &assets::ImportedMaterial::name);
      REQUIRE(found != mesh->materials.end());
      return *found;
    };
    CHECK(named("red").base_color_factor == std::array{1.0f, 0.0f, 0.0f, 1.0f});
    CHECK_FALSE(named("red").albedo_image.has_value());
    const assets::ImportedMaterial &painted = named("painted");
    REQUIRE(painted.albedo_image.has_value());
    CHECK(painted.albedo_image->width == 2u);
    CHECK(painted.albedo_image->pixels[2] == 255u);
    CHECK_FALSE(painted.normal_image.has_value()); /* a height map is no normal map */
  };
  const auto mesh = assets::LoadMesh(assets, "models/part.obj");
  if (!mesh && mesh.error().category == ErrorCategory::UnsupportedFormat) {
    return; /* built without the source importers */
  }
  check(mesh);
  /* On its own, only the directory of the file can be read. */
  check(assets::LoadMeshFromFile((root / "models/part.obj").string()));

  std::ifstream file(root / "models/part.obj", std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(file)), {});
  const auto alone =
      assets::LoadMeshFromMemory({reinterpret_cast<const u8 *>(text.data()), text.size()}, "obj");
  REQUIRE(alone.has_value());
  for (const assets::ImportedMaterial &material : alone->materials) {
    CHECK_FALSE(material.albedo_image.has_value());
  }
  file.close();
  std::filesystem::remove_all(root);
}
#endif
