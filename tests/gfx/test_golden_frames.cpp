/* Renders two small fixed scenes on a real GPU into MOSAIC_GOLDEN_OUTPUT. The comparison with
 * tests/golden is done by scripts/golden_frames.py, which the mosaic_golden_frames CTest entry
 * runs; a case that cannot render says why in skipped.txt there. */
#include <doctest.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include <glm/gtc/matrix_transform.hpp>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/components.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/gfx_2d/renderer_2d_pass.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace {

using namespace mosaic;
using namespace mosaic::gfx;

constexpr u32 kWidth = 320u;
constexpr u32 kHeight = 180u;
constexpr auto kOutputUsage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                              rhi::TextureUsage::TransferSource;

struct GoldenRig {
  std::filesystem::path output;
  std::unique_ptr<rhi::RhiDevice> device;
  Assets assets;
  RenderContext ctx;

  /* False when nothing is to be rendered here. */
  bool Open() {
    const char *dir = std::getenv("MOSAIC_GOLDEN_OUTPUT");
    if (dir == nullptr) {
      MESSAGE("Golden frames are rendered through scripts/golden_frames.py only");
      return false;
    }
    output = dir;
    std::string reason;
#if !defined(MOSAIC_RHI_IS_VULKAN)
    reason = "this build has no Vulkan RHI";
#elif !defined(MOSAIC_GOLDEN_HAS_SHADERS)
    reason = "this build cooks no shaders";
#else
    auto created = rhi::RhiDevice::Create({});
    if (created) {
      device = std::move(*created);
    } else {
      reason = "no Vulkan device: " + created.error().message;
    }
#endif
    if (!reason.empty()) {
      REQUIRE(platform::fs::WriteTextFile(output / "skipped.txt", reason).has_value());
      return false;
    }
    REQUIRE(assets.MountEngineDefaults(platform::GetExecutablePath()).has_value());
    REQUIRE(
        ctx.Initialize(*device, {.width = kWidth, .height = kHeight, .create_swapchain = false}));
    return true;
  }

  void Save(FrameCapture &capture, const char *name) {
    const auto image = capture.Read();
    REQUIRE_MESSAGE(image.has_value(), (image.has_value() ? "" : image.error().message));
    REQUIRE(WritePng(output / name, *image).has_value());
  }
};

} /* namespace */

TEST_CASE("Golden frame: Forward3DPipeline") {
  GoldenRig rig;
  if (!rig.Open()) {
    return;
  }
  gfx_3d::GpuScene scene;
  const auto box = scene.UploadMesh(*rig.device, assets::MakeBoxMesh(1.0f, 1.0f, 1.0f));
  const auto floor = scene.UploadMesh(*rig.device, assets::MakePlaneMesh(12.0f, 12.0f, 1u, 1u));
  const auto blue = scene.CreateMaterial(
      {.base_color = {0.22f, 0.68f, 0.96f, 1.0f}, .metallic = 0.15f, .roughness = 0.35f});
  const auto grey = scene.CreateMaterial({.base_color = {0.4f, 0.42f, 0.45f, 1.0f}});
  REQUIRE((box && floor && blue && grey));
  scene.Submit({.mesh = *floor, .material = *grey});
  scene.Submit({.model = glm::rotate(glm::translate(glm::mat4{1.0f}, {0.0f, 0.8f, 0.0f}), 0.6f,
                                     glm::vec3{0.0f, 1.0f, 0.0f}),
                .mesh = *box,
                .material = *blue});

  auto created = gfx_3d::Forward3DPipeline::Create(
      *rig.device, rig.assets, {.debug_draw = false, .aa_mode = gfx_3d::AntiAliasingMode::None});
  REQUIRE_MESSAGE(created.has_value(), (created.has_value() ? "" : created.error().message));

  gfx_3d::Forward3DFrameInput in{};
  in.scene = &scene;
  in.camera.position = {2.5f, 2.5f, 4.0f};
  in.camera.view =
      glm::lookAt(in.camera.position, glm::vec3{0.0f, 0.5f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
  in.camera.proj = gfx_3d::ReverseZPerspective(in.camera.fovy_rad, 16.0f / 9.0f, in.camera.near_z,
                                               in.camera.far_z);
  const std::array<gfx_3d::GpuLight, 1> lights = {
      gfx_3d::GpuLight::Point({-1.5f, 1.2f, 1.0f}, 5.0f, {1.0f, 0.4f, 0.2f}, 4.0f)};
  in.lights = lights;

  FrameCapture capture;
  /* The later frames run occlusion culling against the depth of the one before. */
  for (u32 i = 0u; i < 3u; ++i) {
    auto frame = rig.ctx.BeginFrame(*rig.device);
    REQUIRE(frame.has_value());
    created->Hud().Clear();
    created->Hud().DrawText(8.0f, 8.0f, 1.5f, "GOLDEN 3D", {1.0f, 1.0f, 1.0f, 1.0f});
    in.output = frame->Target("Golden3D", rhi::Format::B8G8R8A8_UNORM, 0u, 0u, kOutputUsage);
    REQUIRE(created->AddToGraph(*frame, in).has_value());
    if (i == 2u) {
      REQUIRE(capture.AddToGraph(*rig.device, *frame, in.output).has_value());
    }
    const auto ended = rig.ctx.EndFrame(*rig.device, *frame);
    REQUIRE_MESSAGE(ended.has_value(), (ended.has_value() ? "" : ended.error().message));
  }
  rig.Save(capture, "forward3d.png");
  rig.ctx.WaitIdle(*rig.device);
  created->Destroy();
  scene.DestroyAll(*rig.device);
}

TEST_CASE("Golden frame: Renderer2DPass") {
  GoldenRig rig;
  if (!rig.Open()) {
    return;
  }
  auto created = gfx_2d::Renderer2DPass::Create(*rig.device, rig.assets,
                                                {.target_format = rhi::Format::R8G8B8A8_UNORM});
  REQUIRE_MESSAGE(created.has_value(), (created.has_value() ? "" : created.error().message));

  ecs::World world;
  auto &sprite = world.Add<ecs::SpriteComponent>(world.Create());
  sprite.size = {64.0f, 48.0f};
  sprite.color = {0.25f, 0.8f, 0.55f, 1.0f};
  auto &rect = world.Add<ecs::UIRectComponent>(world.Create());
  rect.offset_px = {20.0f, 20.0f};
  rect.size_px = {160.0f, 40.0f};
  rect.color = {0.9f, 0.4f, 0.1f, 0.8f};

  FrameCapture capture;
  auto frame = rig.ctx.BeginFrame(*rig.device);
  REQUIRE(frame.has_value());
  const GraphHandle target =
      frame->Target("Golden2D", rhi::Format::R8G8B8A8_UNORM, 0u, 0u, kOutputUsage);
  (void)created->AddToGraph(*frame, {.target = target,
                                     .world = &world,
                                     .clear_color = {0.06f, 0.08f, 0.12f, 1.0f},
                                     .overlay_hook = [](HudRenderer &hud) {
                                       hud.DrawText(24.0f, 150.0f, 1.5f, "GOLDEN 2D",
                                                    {1.0f, 1.0f, 1.0f, 1.0f});
                                     }});
  REQUIRE(capture.AddToGraph(*rig.device, *frame, target).has_value());
  REQUIRE(rig.ctx.EndFrame(*rig.device, *frame).has_value());
  rig.Save(capture, "renderer2d.png");
  rig.ctx.WaitIdle(*rig.device);
  created->Destroy();
}
