#include <doctest.h>

#include <filesystem>
#include <string>

#include <mosaic/assets/pack_manifest.hpp>
#include <mosaic/base/version.hpp>
#include <mosaic/modules/semver.hpp>
#include <mosaic/platform/filesystem.hpp>

TEST_CASE("Version: the linked library matches the headers") {
  const mosaic::EngineVersion runtime = mosaic::GetEngineVersion();
  const mosaic::EngineVersion header = mosaic::GetHeaderVersion();
  CHECK(runtime.major == header.major);
  CHECK(runtime.minor == header.minor);
  CHECK(runtime.patch == header.patch);
  CHECK(runtime.string == header.string);
  CHECK_FALSE(runtime.git_sha.empty());
  CHECK(header.git_sha.empty());
}

TEST_CASE("Version: the string, the numbers and the host API version agree") {
  const mosaic::EngineVersion version = mosaic::GetEngineVersion();
  CHECK(std::string(version.string) == std::to_string(version.major) + "." +
                                           std::to_string(version.minor) + "." +
                                           std::to_string(version.patch));
  const auto parsed = mosaic::ParseSemVer(version.string);
  REQUIRE(parsed.has_value());
  CHECK(*parsed == mosaic::kHostApiVersion);
}

TEST_CASE("Version: the compatible range is one minor line before 1.0.0, one major line after") {
  constexpr mosaic::SemVer current = mosaic::kHostApiVersion;
  constexpr mosaic::SemVerRange range = mosaic::HostApiRange();
  CHECK(range.Contains(current));
  if constexpr (current.major == 0) {
    CHECK_FALSE(range.Contains({0, static_cast<u16>(current.minor + 1), 0}));
  } else {
    CHECK_FALSE(range.Contains({static_cast<u16>(current.major + 1), 0, 0}));
  }

  CHECK(mosaic::HostApiRange({0, 4, 2}) == mosaic::SemVerRange{{0, 4, 0}, {0, 5, 0}});
  CHECK(mosaic::HostApiRange({1, 4, 2}) == mosaic::SemVerRange{{1, 0, 0}, {2, 0, 0}});
}

TEST_CASE("Version: the engine and sample packs accept this host API") {
  const std::filesystem::path root(MOSAIC_TEST_SOURCE_ROOT);
  for (const char *pack : {"engine/assets", "examples/fps_sample",
                           "examples/fps_sample/mods/overdrive_patch", "examples/hello_2d",
                           "examples/hello_3d", "examples/tps_sample", "examples/vulkan_sandbox"}) {
    CAPTURE(pack);
    std::string text;
    REQUIRE(mosaic::platform::fs::ReadTextFile(root / pack / "pack.json", &text).has_value());
    const auto manifest = mosaic::ParsePackManifest(text);
    REQUIRE(manifest.has_value());
    CHECK(manifest->host_api.Contains(mosaic::kHostApiVersion));
  }
}
