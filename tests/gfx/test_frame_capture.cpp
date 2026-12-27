#include <doctest.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <vector>

#include <mosaic/assets/texture_loader.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/rhi/rhi_device.hpp>

using namespace mosaic;
using namespace mosaic::gfx;

TEST_SUITE("FrameCapture") {

  TEST_CASE("BGRA is swizzled, sRGB bytes pass through, other layouts are refused") {
    CapturedImage image{.format = rhi::Format::B8G8R8A8_UNORM_SRGB,
                        .width = 1u,
                        .height = 1u,
                        .pixels = {10u, 20u, 30u, 40u}};
    CHECK(ToRgba8(image).value() == std::vector<u8>{30u, 20u, 10u, 40u});
    image.format = rhi::Format::R8G8B8A8_UNORM;
    CHECK(ToRgba8(image).value() == image.pixels);
    image.format = rhi::Format::R16G16B16A16_FLOAT;
    CHECK_FALSE(ToRgba8(image).has_value());
    image.format = rhi::Format::R8G8B8A8_UNORM;
    image.height = 2u;
    CHECK_FALSE(ToRgba8(image).has_value());
  }

  TEST_CASE("Screenshot arguments") {
    const auto parse = [](std::vector<const char *> args, ScreenshotOption &out) {
      return out.ParseArgs(static_cast<int>(args.size()), args.data()).has_value();
    };
    ScreenshotOption none;
    CHECK(parse({"app", "--max-frames", "5"}, none));
    CHECK_FALSE(none.Requested());
    CHECK(none.Finish().has_value());

    ScreenshotOption both;
    CHECK(parse({"app", "--screenshot", "a.png", "--screenshot-frame=7"}, both));
    CHECK(both.Path() == "a.png");
    CHECK(both.Frame() == 7u);
    CHECK_FALSE(both.Finish().has_value()); /* requested, never rendered */

    for (const std::vector<const char *> &bad :
         {std::vector<const char *>{"--screenshot"},
          std::vector<const char *>{"--screenshot", "--max-frames"},
          std::vector<const char *>{"--screenshot-frame", "3"},
          std::vector<const char *>{"--screenshot=a.png", "--screenshot-frame", "-1"}}) {
      ScreenshotOption option;
      CHECK_FALSE(parse(bad, option));
    }
  }

  TEST_CASE("The due frame is captured with its rows unpacked and written as PNG") {
    auto dev_res = rhi::RhiDevice::Create({});
    if (!dev_res) {
      MESSAGE("Skipping: no RHI device: ", dev_res.error().message);
      return;
    }
    auto &device = **dev_res;
    RenderContext ctx;
    REQUIRE(ctx.Initialize(device, {.width = 3u, .height = 2u, .create_swapchain = false}));

    /* Three texels a row are far below the buffer row alignment, so the rows must be unpacked. */
    std::array<u8, 24> texels{};
    for (size_t i = 0u; i < texels.size(); ++i) {
      texels[i] = static_cast<u8>(i * 10u + 1u);
    }
    auto source = device.CreateTexture(
        {.format = rhi::Format::B8G8R8A8_UNORM,
         .width = 3u,
         .height = 2u,
         .usage = rhi::TextureUsage::TransferDestination | rhi::TextureUsage::TransferSource});
    auto staging = device.CreateBuffer({.size = texels.size(),
                                        .usage = rhi::BufferUsage::TransferSource,
                                        .memory = rhi::MemoryAccess::Upload});
    REQUIRE((source && staging));
    std::memcpy(device.MapBuffer(*staging).value().data(), texels.data(), texels.size());
    REQUIRE(device.FlushMappedBuffer(*staging).has_value());
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "mosaic_frame_capture_test.png";
    const std::string path_arg = "--screenshot=" + path.string();
    const std::array<const char *, 2> argv = {path_arg.c_str(), "--screenshot-frame=1"};
    ScreenshotOption shot;
    REQUIRE(shot.ParseArgs(2, argv.data()).has_value());

    for (u64 index = 0u; index < 2u; ++index) {
      auto frame = ctx.BeginFrame(device);
      REQUIRE(frame.has_value());
      const GraphHandle handle = frame->ImportTexture(
          "Source", *source, rhi::Format::B8G8R8A8_UNORM, 3u, 2u, 0u, 0u, true);
      frame->AddPass("Upload")
          .Write(handle, rhi::ImageLayout::TransferDestination, rhi::PipelineStage::Transfer,
                 rhi::AccessFlags::TransferWrite)
          .Execute([&](RenderPassCtx &pass) -> VoidResult {
            return pass.encoder.CopyBufferToTexture(*staging, *source,
                                                    rhi::ImageLayout::TransferDestination,
                                                    {.texture = {.width = 3u, .height = 2u}});
          });
      shot.AddToGraph(device, *frame, handle, index);
      const auto ended = ctx.EndFrame(device, *frame);
      REQUIRE_MESSAGE(ended.has_value(), (ended.has_value() ? "" : ended.error().message));
      CHECK_FALSE(shot.Written());
    }
    REQUIRE(shot.Finish().has_value());
    CHECK(shot.Written());

    std::vector<std::byte> png;
    REQUIRE(platform::fs::ReadFile(path, &png).has_value());
    const auto decoded =
        assets::DecodeImageFromMemory({reinterpret_cast<const u8 *>(png.data()), png.size()});
    REQUIRE(decoded.has_value());
    CHECK(decoded->width == 3u);
    CHECK(decoded->height == 2u);
    REQUIRE(decoded->pixels.size() == texels.size());
    for (size_t i = 0u; i < texels.size(); i += 4u) {
      CHECK(decoded->pixels[i] == texels[i + 2u]);
      CHECK(decoded->pixels[i + 1u] == texels[i + 1u]);
      CHECK(decoded->pixels[i + 2u] == texels[i]);
      CHECK(decoded->pixels[i + 3u] == 255u);
    }
    std::filesystem::remove(path);
    ctx.WaitIdle(device);
    CHECK(device.Destroy(*source).has_value());
    CHECK(device.Destroy(*staging).has_value());
  }
}
