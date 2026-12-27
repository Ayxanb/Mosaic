#pragma once

#include <doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

#include <mosaic/assets/assets.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

namespace mosaic::test {

/* Every SPIR-V path a built-in render pass loads. */
inline constexpr std::array<std::string_view, 42> kBuiltinShaderPaths = {
    "assets/shaders/bloom_downsample.fragment.spv",
    "assets/shaders/bloom_downsample.vertex.spv",
    "assets/shaders/bloom_upsample.fragment.spv",
    "assets/shaders/bloom_upsample.vertex.spv",
    "assets/shaders/cluster_cull.compute.spv",
    "assets/shaders/cull.compute.spv",
    "assets/shaders/debug_line.fragment.spv",
    "assets/shaders/debug_line.vertex.spv",
    "assets/shaders/decal.fragment.spv",
    "assets/shaders/decal.vertex.spv",
    "assets/shaders/depth_velocity.fragment.spv",
    "assets/shaders/depth_velocity.vertex.spv",
    "assets/shaders/forward_pbr.fragment.spv",
    "assets/shaders/forward_pbr.vertex.spv",
    "assets/shaders/forward_pbr_opaque.fragment.spv",
    "assets/shaders/forward_pbr_tess.domain.spv",
    "assets/shaders/forward_pbr_tess.hull.spv",
    "assets/shaders/forward_pbr_tess.vertex.spv",
    "assets/shaders/fxaa_cas_post.fragment.spv",
    "assets/shaders/fxaa_cas_post.vertex.spv",
    "assets/shaders/hzb_build.compute.spv",
    "assets/shaders/outline.fragment.spv",
    "assets/shaders/outline.vertex.spv",
    "assets/shaders/particle_3d.fragment.spv",
    "assets/shaders/particle_3d.vertex.spv",
    "assets/shaders/shadow_depth.fragment.spv",
    "assets/shaders/shadow_depth.vertex.spv",
    "assets/shaders/skinning.compute.spv",
    "assets/shaders/sky_dome.fragment.spv",
    "assets/shaders/sky_dome.vertex.spv",
    "assets/shaders/ssao.fragment.spv",
    "assets/shaders/ssao.vertex.spv",
    "assets/shaders/ssao_blur.fragment.spv",
    "assets/shaders/ssao_blur.vertex.spv",
    "assets/shaders/taa_resolve.fragment.spv",
    "assets/shaders/taa_resolve.vertex.spv",
    "assets/shaders/tonemap_post.fragment.spv",
    "assets/shaders/tonemap_post.vertex.spv",
    "assets/shaders/ui_quad.fragment.spv",
    "assets/shaders/ui_quad.vertex.spv",
    "assets/shaders/water_surface.fragment.spv",
    "assets/shaders/water_surface.vertex.spv"};

/* An Assets mount holding a header-only SPIR-V stub at each built-in shader path, which is enough
 * for the Null RHI to create pipelines. */
class StubShaders {
public:
  /* A non-empty filter mounts only the paths containing one of its entries, to show that nothing
   * else is loaded. */
  explicit StubShaders(std::initializer_list<std::string_view> only = {}) {
    static std::atomic<u32> counter{0u};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root_ =
        std::filesystem::temp_directory_path() / ("mosaic_stub_shaders_" + std::to_string(stamp) +
                                                  "_" + std::to_string(counter.fetch_add(1u)));
    std::filesystem::create_directories(root_ / "assets" / "shaders");
    const std::array<u32, 5> stub = {gfx::kSpirvMagic, 0x00010500u, 0u, 1u, 0u};
    for (const std::string_view path : kBuiltinShaderPaths) {
      const auto matches = [path](std::string_view part) { return path.contains(part); };
      if (only.size() != 0u && std::ranges::none_of(only, matches)) {
        continue;
      }
      REQUIRE(platform::fs::WriteFile(root_ / path, std::as_bytes(std::span<const u32, 5>(stub)))
                  .has_value());
    }
    REQUIRE(assets_.MountDirectory("stub.shaders", root_.string()).has_value());
  }

  StubShaders(const StubShaders &) = delete;
  StubShaders &operator=(const StubShaders &) = delete;

  ~StubShaders() {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  [[nodiscard]] const Assets &Get() const noexcept { return assets_; }

private:
  std::filesystem::path root_;
  Assets assets_;
};

} /* namespace mosaic::test */
