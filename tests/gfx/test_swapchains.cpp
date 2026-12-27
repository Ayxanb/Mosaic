#include <doctest.h>

#include <utility>

#include <mosaic/rhi/rhi_device.hpp>

#include "../../engine/src/rhi/rhi_validate.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::rhi;

constexpr u32 Bit(CompositeAlpha mode) { return 1u << static_cast<u32>(mode); }

} /* namespace */

TEST_CASE("Composite alpha keeps the requested mode, else inherits, else is opaque") {
  using rhi::detail::SelectCompositeAlpha;
  constexpr u32 kOpaque = Bit(CompositeAlpha::Opaque);
  constexpr u32 kPre = Bit(CompositeAlpha::PreMultiplied);
  constexpr u32 kPost = Bit(CompositeAlpha::PostMultiplied);
  constexpr u32 kInherit = Bit(CompositeAlpha::Inherit);

  CHECK(SelectCompositeAlpha(kOpaque | kPre | kInherit, CompositeAlpha::PreMultiplied) ==
        CompositeAlpha::PreMultiplied);
  CHECK(SelectCompositeAlpha(kOpaque | kPost | kInherit, CompositeAlpha::PreMultiplied) ==
        CompositeAlpha::Inherit);
  CHECK(SelectCompositeAlpha(kOpaque | kPost, CompositeAlpha::PreMultiplied) ==
        CompositeAlpha::Opaque);
  CHECK(SelectCompositeAlpha(kOpaque | kPre | kInherit, CompositeAlpha::Opaque) ==
        CompositeAlpha::Opaque);
  /* A surface without an opaque mode still gets a swapchain. */
  CHECK(SelectCompositeAlpha(kPost | kInherit, CompositeAlpha::Opaque) ==
        CompositeAlpha::PostMultiplied);
}

#if defined(MOSAIC_RHI_IS_NULL) && MOSAIC_RHI_IS_NULL

namespace {

constexpr window::WindowHandle kMainWindow{1u};
constexpr window::WindowHandle kPanelWindow{2u};

[[nodiscard]] Result<TimelinePoint> SubmitClear(RhiDevice &device, const Acquisition &target,
                                                const Acquisition &submitted) {
  MOSAIC_TRY_ASSIGN(CommandEncoder encoder, device.BeginCommands(QueueType::Graphics));
  MOSAIC_TRY(
      encoder.Barrier(TextureBarrier{.texture = target.image,
                                     .after = {PipelineStage::ColorOutput, AccessFlags::ColorWrite},
                                     .new_layout = ImageLayout::ColorAttachment}));
  MOSAIC_TRY(encoder.Barrier(
      TextureBarrier{.texture = target.image,
                     .before = {PipelineStage::ColorOutput, AccessFlags::ColorWrite},
                     .old_layout = ImageLayout::ColorAttachment,
                     .new_layout = ImageLayout::Present}));
  return device.Submit(std::move(encoder), {.acquisition = &submitted});
}

} /* namespace */

TEST_CASE("Two windows present from one device in the same frame") {
  auto created = RhiDevice::Create({.presentation_window = kMainWindow});
  REQUIRE(created);
  RhiDevice &device = **created;
  auto main = device.CreateSwapchain({.width = 64u, .height = 48u});
  auto panel = device.CreateSwapchain({.width = 32u, .height = 16u, .window = kPanelWindow});
  REQUIRE(main);
  REQUIRE(panel);

  for (u32 frame = 0u; frame < 3u; ++frame) {
    auto main_image = device.Acquire(*main);
    auto panel_image = device.Acquire(*panel);
    REQUIRE(main_image);
    REQUIRE(panel_image);
    CHECK(main_image->image != panel_image->image);
    CHECK(main_image->width == 64u);
    CHECK(panel_image->width == 32u);

    CHECK_FALSE(SubmitClear(device, *panel_image, *main_image));
    REQUIRE(SubmitClear(device, *panel_image, *panel_image));
    REQUIRE(SubmitClear(device, *main_image, *main_image));
    CHECK(device.Present(*main_image) == SwapchainStatus::Ready);
    CHECK(device.Present(*panel_image) == SwapchainStatus::Ready);
  }
}

TEST_CASE("A window has one swapchain at a time") {
  auto created = RhiDevice::Create({.presentation_window = kMainWindow});
  REQUIRE(created);
  RhiDevice &device = **created;
  auto main = device.CreateSwapchain({.width = 64u, .height = 48u});
  REQUIRE(main);
  CHECK_FALSE(device.CreateSwapchain({.width = 64u, .height = 48u}));
  /* The default window named explicitly is still the same window. */
  CHECK_FALSE(device.CreateSwapchain({.width = 64u, .height = 48u, .window = kMainWindow}));

  auto panel = device.CreateSwapchain({.width = 32u, .height = 16u, .window = kPanelWindow});
  REQUIRE(panel);
  CHECK_FALSE(device.CreateSwapchain({.width = 32u, .height = 16u, .window = kPanelWindow}));
  REQUIRE(device.Destroy(*panel));
  CHECK(device.CreateSwapchain({.width = 32u, .height = 16u, .window = kPanelWindow}));
}

TEST_CASE("Resizing one swapchain keeps its window and leaves the others alone") {
  auto created = RhiDevice::Create({.presentation_window = kMainWindow});
  REQUIRE(created);
  RhiDevice &device = **created;
  auto main = device.CreateSwapchain({.width = 64u, .height = 48u});
  auto panel = device.CreateSwapchain({.width = 32u,
                                       .height = 16u,
                                       .composite_alpha = CompositeAlpha::PreMultiplied,
                                       .window = kPanelWindow});
  REQUIRE(main);
  REQUIRE(panel);
  CHECK(device.GetSwapchainCompositeAlpha(*main) == CompositeAlpha::Opaque);
  CHECK(device.GetSwapchainCompositeAlpha(*panel) == CompositeAlpha::PreMultiplied);

  CHECK_FALSE(device.ResizeSwapchain(*panel, {.width = 80u, .height = 40u, .window = kMainWindow}));
  REQUIRE(device.ResizeSwapchain(*panel, {.width = 80u, .height = 40u}));
  CHECK_FALSE(device.CreateSwapchain({.width = 8u, .height = 8u, .window = kPanelWindow}));

  auto main_image = device.Acquire(*main);
  auto panel_image = device.Acquire(*panel);
  REQUIRE(main_image);
  REQUIRE(panel_image);
  CHECK(main_image->width == 64u);
  CHECK(panel_image->width == 80u);
  CHECK(panel_image->height == 40u);
  CHECK(device.ReleaseAcquiredImage(*main_image));
  CHECK(device.ReleaseAcquiredImage(*panel_image));
}

#endif
