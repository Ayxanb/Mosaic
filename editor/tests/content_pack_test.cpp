#include <doctest/doctest.h>

#include <mosaic/assets/assets.hpp>

TEST_CASE("the editor base pack mounts and holds every font") {
  mosaic::Assets assets;
  const auto manifest = assets.MountPack(EDITOR_SOURCE_ASSETS_DIR);
  REQUIRE(manifest.has_value());
  CHECK(manifest->id == "mosaic.editor.base");

  for (const char *font : {"fonts/Inter-Regular.ttf", "fonts/Inter-SemiBold.ttf",
                           "fonts/JetBrainsMono-Regular.ttf", "fonts/lucide.ttf"}) {
    CAPTURE(font);
    const auto exists = assets.Exists(font);
    REQUIRE(exists.has_value());
    CHECK(*exists);
  }
}
