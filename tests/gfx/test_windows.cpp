#include <doctest.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>

#include <mosaic/gfx/render_context.hpp>
#include <mosaic/platform/window.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;

/* Closes its window; hidden, so that a test run shows nothing. */
class TestWindow {
public:
  explicit TestWindow(u32 width, u32 height, window::Flags flags = window::Flags::None)
      : handle(window::Open({.title = "mosaic test",
                             .width = width,
                             .height = height,
                             .flags = flags | window::Flags::Hidden})) {}
  TestWindow(const TestWindow &) = delete;
  TestWindow &operator=(const TestWindow &) = delete;
  ~TestWindow() { window::Close(handle); }
  const window::WindowHandle handle;
};

[[nodiscard]] VoidResult ClearFrame(rhi::RhiDevice &device, gfx::RenderContext &context,
                                    u32 &drawn) {
  MOSAIC_TRY_ASSIGN(gfx::FrameBuilder frame, context.BeginFrame(device));
  if (frame.IsSkipped())
    return {};
  const gfx::GraphHandle screen = frame.ImportSwapchain();
  frame.AddPass("Clear").Write(screen).Execute([screen](gfx::RenderPassCtx &ctx) -> VoidResult {
    const std::array colors{
        rhi::RenderingAttachment{.texture = ctx.Texture(screen), .load = rhi::LoadOp::CLEAR}};
    MOSAIC_TRY(
        ctx.encoder.BeginRendering({.width = ctx.width, .height = ctx.height, .colors = colors}));
    return ctx.encoder.EndRendering();
  });
  MOSAIC_TRY(context.EndFrame(device, frame));
  ++drawn;
  return {};
}

} /* namespace */

TEST_CASE("Window hooks work on a live window and refuse a dead one") {
  const window::WindowHandle dead{12345u};
  CHECK_FALSE(window::IsTransparent(dead));
  CHECK(window::GetContentScale(dead) == 1.0f);
  CHECK_FALSE(window::SetBackdropEffect(dead, window::BackdropEffect::None, true));
  CHECK_FALSE(window::SetHitTestCallback(dead, {}));
  CHECK_FALSE(window::SetTextInput(dead, true));
  CHECK_FALSE(window::SetFullscreen(dead, true));
  CHECK_FALSE(window::SetTextInputArea(dead, 0, 0, 1u, 1u));

  const TestWindow opaque(320u, 200u);
  if (!opaque.handle.IsValid()) {
    WARN_MESSAGE(false, "skipped: no windows can be opened here");
    return;
  }
  CHECK_FALSE(window::IsTransparent(opaque.handle));
  CHECK(window::GetContentScale(opaque.handle) >= 0.5f);
  CHECK(
      window::SetHitTestCallback(opaque.handle, [](i32, i32) { return window::HitTest::Caption; }));
  CHECK(window::SetHitTestCallback(opaque.handle, {}));
  CHECK(window::SetTextInputArea(opaque.handle, 10, 20, 2u, 16u));
  CHECK(window::SetTextInput(opaque.handle, false));
  CHECK(window::SetTextInput(opaque.handle, true));

  const TestWindow transparent(320u, 200u, window::Flags::Transparent | window::Flags::Borderless);
  REQUIRE(transparent.handle.IsValid());
  CHECK(window::IsTransparent(transparent.handle));
  CHECK(window::SetBackdropEffect(transparent.handle, window::BackdropEffect::None, true));
}

TEST_CASE("Two windows are drawn from one device, each by its own render context") {
  const TestWindow main(320u, 200u);
  const TestWindow panel(160u, 120u, window::Flags::Transparent);
  if (!main.handle.IsValid() || !panel.handle.IsValid()) {
    WARN_MESSAGE(false, "skipped: no windows can be opened here");
    return;
  }
  const char *validation = std::getenv("MOSAIC_RHI_VALIDATION");
  auto created = rhi::RhiDevice::Create(
      {.presentation_window = main.handle,
       .validation = validation != nullptr && std::strcmp(validation, "1") == 0});
  if (!created) {
    WARN_MESSAGE(false, "skipped: ", created.error().message);
    return;
  }
  rhi::RhiDevice &device = **created;

  gfx::RenderContext main_context;
  gfx::RenderContext panel_context;
  REQUIRE(main_context.Initialize(
      device, {.width = window::GetWidth(main.handle), .height = window::GetHeight(main.handle)}));
  REQUIRE(panel_context.Initialize(device, {.width = window::GetWidth(panel.handle),
                                            .height = window::GetHeight(panel.handle),
                                            .enable_gpu_profiler = false,
                                            .composite_alpha = rhi::CompositeAlpha::PreMultiplied,
                                            .window = panel.handle}));
  CHECK(device.GetSwapchainCompositeAlpha(main_context.Swapchain()) == rhi::CompositeAlpha::Opaque);
  CHECK(device.GetSwapchainCompositeAlpha(panel_context.Swapchain()));

  u32 main_drawn = 0u;
  u32 panel_drawn = 0u;
  for (u32 frame = 0u; frame < 6u; ++frame) {
    if (frame == 3u)
      REQUIRE(panel_context.Resize(device, window::GetWidth(panel.handle),
                                   window::GetHeight(panel.handle)));
    if (frame == 4u) {
      REQUIRE(main_context.SetVsync(device, false));
      CHECK_FALSE(main_context.Vsync());
    }
    REQUIRE(ClearFrame(device, main_context, main_drawn));
    REQUIRE(ClearFrame(device, panel_context, panel_drawn));
  }
  CHECK(main_drawn > 0u);
  CHECK(panel_drawn > 0u);

  /* The panel goes away while the main window keeps presenting. */
  panel_context.Destroy(device);
  REQUIRE(ClearFrame(device, main_context, main_drawn));
  main_context.Destroy(device);
}
