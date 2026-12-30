#include <doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_2d/scene_2d_assets.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::gfx_2d;

/* Uncompressed 2x1 true-color TGA. */
constexpr std::string_view kTga{"\0\0\2\0\0\0\0\0\0\0\0\0\2\0\1\0\x18\x20\0\0\xff\0\xff\0", 24u};

struct Rig {
  std::filesystem::path root;
  std::unique_ptr<rhi::RhiDevice> device;
  Assets content;
  std::unique_ptr<Scene2DAssets> assets;

  Rig() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root = std::filesystem::temp_directory_path() / ("mosaic_scene_2d_" + std::to_string(stamp));
    Write("icon.tga", kTga);
    Write("bad.ttf", "not a font");
    REQUIRE(content.MountDirectory("base", root.string()).has_value());
    auto created = rhi::RhiDevice::Create({});
    if (!created) {
#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL
      REQUIRE_MESSAGE(created.has_value(),
                      "Null RHI RhiDevice::Create failed: ", created.error().message);
#else
      MESSAGE("Skipping Scene2DAssets test (no RHI device): ", created.error().message);
      return;
#endif
    }
    device = std::move(*created);
    auto loader = Scene2DAssets::Create(*device, content);
    REQUIRE(loader.has_value());
    assets = std::make_unique<Scene2DAssets>(std::move(*loader));
  }
  Rig(const Rig &) = delete;
  Rig &operator=(const Rig &) = delete;
  ~Rig() {
    assets.reset();
    device.reset();
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
  }

  void Write(const std::string &name, std::string_view text) const {
    std::filesystem::create_directories(root);
    std::ofstream(root / name, std::ios::binary) << text;
  }

  void Settle() {
    for (int i = 0; i < 5000; ++i) {
      REQUIRE(assets->Update().has_value());
      if (assets->PendingCount() == 0u) {
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    FAIL("Assets are still loading");
  }
};

} /* namespace */

TEST_SUITE("Scene2DAssets") {

  TEST_CASE("A texture is there once it has been asked for and loaded") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    CHECK(rig.assets->SamplerSlot() != 0u);
    CHECK(rig.assets->Texture("icon.tga").slot == 0u);
    CHECK(rig.assets->PendingCount() == 1u);
    rig.Settle();
    const Texture2DRef icon = rig.assets->Texture("icon.tga");
    CHECK(icon.slot != 0u);
    CHECK(icon.width == 2u);
    CHECK(icon.height == 1u);

    /* A broken new version leaves the previous one. */
    rig.Write("icon.tga", "not an image");
    rig.assets->Reload("icon.tga");
    rig.assets->Reload("unused.png");
    rig.Settle();
    CHECK(rig.assets->Texture("icon.tga").slot == icon.slot);
    CHECK(rig.assets->LoadError("icon.tga") != nullptr);

    rig.Write("icon.tga", kTga);
    rig.assets->Clear();
    CHECK(rig.assets->Texture("icon.tga").slot == 0u);
    rig.Settle();
    CHECK(rig.assets->Texture("icon.tga").slot != 0u);
  }

  TEST_CASE("Files that do not load are reported once and stay away") {
    Rig rig;
    if (!rig.device) {
      return;
    }
    CHECK(rig.assets->Texture("").slot == 0u);
    CHECK(rig.assets->Font("") == nullptr);
    CHECK(rig.assets->PendingCount() == 0u);
    (void)rig.assets->Texture("none.png");
    (void)rig.assets->Font("bad.ttf");
    rig.Settle();
    CHECK(rig.assets->Texture("none.png").slot == 0u);
    CHECK(rig.assets->Font("bad.ttf") == nullptr);
    CHECK(rig.assets->PendingCount() == 0u);
    CHECK(rig.assets->LoadError("none.png") != nullptr);
    CHECK(rig.assets->LoadError("bad.ttf") != nullptr);
    CHECK(rig.assets->LoadError("icon.tga") == nullptr);
  }
}
