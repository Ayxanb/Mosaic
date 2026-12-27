/* Real-GPU Vulkan verification suite exercising every graphical pass with
 * validation enabled and pixel-readback assertions. Skips cleanly with a
 * warning on Null-RHI builds or when no Vulkan ICD / cooked shaders exist. */
#include <doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/components.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/gfx_2d/renderer_2d.hpp>
#include <mosaic/gfx_2d/renderer_2d_pass.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#if defined(MOSAIC_VULKAN_PASSES_HAS_ANIM_GFX) && MOSAIC_VULKAN_PASSES_HAS_ANIM_GFX
#include <mosaic/anim_gfx/gpu_skinning_runtime.hpp>
#endif

namespace {

using namespace mosaic;
using namespace mosaic::gfx;

constexpr u32 kW = 160u;
constexpr u32 kH = 90u;
constexpr auto kOutputUsage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                              rhi::TextureUsage::TransferSource;

struct PixelRgba {
  u8 r = 0u;
  u8 g = 0u;
  u8 b = 0u;
  u8 a = 0u;
};

struct MeanRgb {
  f32 r = 0.0f;
  f32 g = 0.0f;
  f32 b = 0.0f;

  [[nodiscard]] f32 Luma() const noexcept { return 0.2126f * r + 0.7152f * g + 0.0722f * b; }
};

[[nodiscard]] PixelRgba SampleRgba(const std::vector<u8> &rgba, u32 w, u32 h, u32 x, u32 y) {
  const u32 cx = std::min(x, w - 1u);
  const u32 cy = std::min(y, h - 1u);
  const size_t i = (static_cast<size_t>(cy) * w + cx) * 4u;
  return {rgba[i + 0u], rgba[i + 1u], rgba[i + 2u], rgba[i + 3u]};
}

[[nodiscard]] MeanRgb RegionMeanRgb(const std::vector<u8> &rgba, u32 w, u32 h, u32 x0, u32 y0,
                                    u32 x1, u32 y1) {
  const u32 cx0 = std::min(x0, w - 1u);
  const u32 cy0 = std::min(y0, h - 1u);
  const u32 cx1 = std::min(std::max(x1, cx0 + 1u), w);
  const u32 cy1 = std::min(std::max(y1, cy0 + 1u), h);
  f64 sr = 0.0, sg = 0.0, sb = 0.0;
  u64 count = 0u;
  for (u32 y = cy0; y < cy1; ++y) {
    for (u32 x = cx0; x < cx1; ++x) {
      const PixelRgba p = SampleRgba(rgba, w, h, x, y);
      sr += p.r;
      sg += p.g;
      sb += p.b;
      ++count;
    }
  }
  const f64 inv = (count > 0u) ? (1.0 / static_cast<f64>(count)) : 0.0;
  return {static_cast<f32>(sr * inv), static_cast<f32>(sg * inv), static_cast<f32>(sb * inv)};
}

[[nodiscard]] u32 CountDiffPixels(const std::vector<u8> &a, const std::vector<u8> &b,
                                  int threshold) {
  if (a.size() != b.size()) {
    return 0u;
  }
  u32 diff = 0u;
  for (size_t i = 0u; i + 3u < a.size(); i += 4u) {
    const int dr = std::abs(static_cast<int>(a[i + 0u]) - static_cast<int>(b[i + 0u]));
    const int dg = std::abs(static_cast<int>(a[i + 1u]) - static_cast<int>(b[i + 1u]));
    const int db = std::abs(static_cast<int>(a[i + 2u]) - static_cast<int>(b[i + 2u]));
    if (std::max({dr, dg, db}) > threshold) {
      ++diff;
    }
  }
  return diff;
}

[[nodiscard]] assets::LoadedMesh MakeQuadXY(f32 sx, f32 sy) {
  const f32 hx = sx * 0.5f;
  const f32 hy = sy * 0.5f;
  assets::LoadedMesh m;
  m.vertices = {
      {-hx, -hy, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
      {hx, -hy, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
      {hx, hy, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
      {-hx, hy, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
  };
  m.indices = {0u, 1u, 2u, 0u, 2u, 3u};
  return m;
}

struct VulkanPassRig {
  std::unique_ptr<rhi::RhiDevice> device;
  Assets assets;
  RenderContext ctx;
  StagingUploader uploader;

  bool Open(const char *test_name) {
#if !defined(MOSAIC_RHI_IS_VULKAN) || !MOSAIC_RHI_IS_VULKAN
    (void)test_name;
    return false;
#elif !defined(MOSAIC_GOLDEN_HAS_SHADERS)
    (void)test_name;
    return false;
#else
    auto created = rhi::RhiDevice::Create({.presentation_window = {}, .validation = true});
    if (!created) {
      std::fprintf(stderr, "[WARN] %s skipped - Vulkan ICD unavailable: %s\n", test_name,
                   created.error().message.c_str());
      WARN_MESSAGE(false, test_name, " skipped: ", created.error().message);
      return false;
    }
    device = std::move(*created);
    REQUIRE(assets.MountEngineDefaults(platform::GetExecutablePath()).has_value());
    REQUIRE(ctx.Initialize(*device, {.width = kW, .height = kH, .create_swapchain = false}));
    auto up = StagingUploader::Create(*device);
    REQUIRE(up.has_value());
    uploader = std::move(*up);
    return true;
#endif
  }

  ~VulkanPassRig() {
    if (device) {
      ctx.WaitIdle(*device);
      uploader.Reset();
    }
  }

  std::vector<u8> RenderFrames(gfx_3d::Forward3DPipeline &pipe, gfx_3d::Forward3DFrameInput &in,
                               u32 frames = 1u) {
    FrameCapture capture;
    for (u32 i = 0u; i < frames; ++i) {
      auto frame = ctx.BeginFrame(*device);
      REQUIRE(frame.has_value());
      in.output =
          frame->Target("VulkanPassTestOut", rhi::Format::R8G8B8A8_UNORM, 0u, 0u, kOutputUsage);
      const auto added = pipe.AddToGraph(*frame, in);
      REQUIRE_MESSAGE(added.has_value(), (added.has_value() ? "" : added.error().message));
      if (i + 1u == frames) {
        REQUIRE(capture.AddToGraph(*device, *frame, in.output).has_value());
      }
      const auto ended = ctx.EndFrame(*device, *frame);
      REQUIRE_MESSAGE(ended.has_value(), (ended.has_value() ? "" : ended.error().message));
    }
    const auto img = capture.Read();
    REQUIRE_MESSAGE(img.has_value(), (img.has_value() ? "" : img.error().message));
    const auto rgba = ToRgba8(*img);
    REQUIRE(rgba.has_value());
    return *rgba;
  }

  GpuTexture2D UploadRgba(u32 w, u32 h, const std::vector<u8> &pixels, rhi::Format fmt,
                          bool mips = false) {
    auto enc = device->BeginCommands(rhi::QueueType::Graphics);
    REQUIRE(enc.has_value());
    auto tex = UploadTexture2D(*device, uploader, *enc, w, h, pixels, fmt, mips);
    REQUIRE_MESSAGE(tex.has_value(), (tex.has_value() ? "" : tex.error().message));
    auto pt = uploader.Submit(*device, std::move(*enc));
    REQUIRE(pt.has_value());
    REQUIRE(device->Wait(*pt).has_value());
    uploader.Reclaim(*device);
    return *tex;
  }
};

gfx_3d::RenderCameraDesc MakeLookCamera(const glm::vec3 &pos, const glm::vec3 &target) {
  gfx_3d::RenderCameraDesc cam{};
  cam.position = pos;
  cam.fovy_rad = glm::radians(55.0f);
  cam.near_z = 0.1f;
  cam.far_z = 100.0f;
  cam.view = glm::lookAt(pos, target, glm::vec3{0.0f, 1.0f, 0.0f});
  cam.proj = gfx_3d::ReverseZPerspective(cam.fovy_rad, static_cast<f32>(kW) / static_cast<f32>(kH),
                                         cam.near_z, cam.far_z);
  return cam;
}

TEST_CASE("VulkanPass: ForwardPBR materials, additive blend, alpha-clip, darkness, IBL, "
          "tessellation, CPU fallback") {
  VulkanPassRig rig;
  if (!rig.Open("ForwardPBR materials")) {
    return;
  }

  auto pipe_res = gfx_3d::Forward3DPipeline::Create(*rig.device, rig.assets,
                                                    {.shadows = true,
                                                     .clustered_lights = true,
                                                     .ssao = true,
                                                     .aa_mode = gfx_3d::AntiAliasingMode::None});
  REQUIRE_MESSAGE(pipe_res.has_value(), (pipe_res.has_value() ? "" : pipe_res.error().message));
  auto &pipe = *pipe_res;

  auto samp_res = CreateLinearRepeatSampler(*rig.device, 1.0f);
  REQUIRE(samp_res.has_value());
  auto samp_slot = rig.device->GetBindlessIndex(*samp_res, rhi::DescriptorTable::Sampler);
  REQUIRE(samp_slot.has_value());

  /* Left half opaque white, right half transparent (alpha 0) for AlphaClip check. */
  std::vector<u8> half_alpha(16u * 16u * 4u, 0u);
  for (u32 y = 0u; y < 16u; ++y) {
    for (u32 x = 0u; x < 16u; ++x) {
      const size_t i = (static_cast<size_t>(y) * 16u + x) * 4u;
      half_alpha[i + 0u] = 255u;
      half_alpha[i + 1u] = 255u;
      half_alpha[i + 2u] = 255u;
      half_alpha[i + 3u] = (x < 8u) ? 255u : 0u;
    }
  }
  GpuTexture2D alpha_tex =
      rig.UploadRgba(16u, 16u, half_alpha, rhi::Format::R8G8B8A8_UNORM_SRGB, false);

  std::vector<u8> height_pixels(16u * 16u * 4u, 128u);
  for (size_t i = 3u; i < height_pixels.size(); i += 4u) {
    height_pixels[i] = 255u;
  }
  GpuTexture2D height_tex =
      rig.UploadRgba(16u, 16u, height_pixels, rhi::Format::R8G8B8A8_UNORM, true);

  ProceduralIblResources ibl{};
  {
    auto enc = rig.device->BeginCommands(rhi::QueueType::Graphics);
    REQUIRE(enc.has_value());
    auto ibl_res = GenerateProceduralSkyIbl(*rig.device, rig.uploader, *enc, {});
    REQUIRE(ibl_res.has_value());
    ibl = std::move(*ibl_res);
    auto pt = rig.uploader.Submit(*rig.device, std::move(*enc));
    REQUIRE(pt.has_value());
    REQUIRE(rig.device->Wait(*pt).has_value());
    rig.uploader.Reclaim(*rig.device);
  }

  /* 1. True pitch-black darkness (no ambient floor) + emissive check. */
  {
    gfx_3d::GpuScene scene;
    const auto quad = scene.UploadMesh(*rig.device, MakeQuadXY(2.0f, 2.0f));
    const auto dark_mat = scene.CreateMaterial({.base_color = {0.8f, 0.8f, 0.8f, 1.0f}});
    const auto emit_mat = scene.CreateMaterial({.base_color = {0.0f, 0.0f, 0.0f, 1.0f},
                                                .emissive_strength = 4.0f,
                                                .emissive_color = {1.0f, 1.0f, 1.0f}});
    REQUIRE((quad && dark_mat && emit_mat));
    scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {-1.2f, 0.0f, 0.0f}),
                  .mesh = *quad,
                  .material = *dark_mat});
    scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {1.2f, 0.0f, 0.0f}),
                  .mesh = *quad,
                  .material = *emit_mat});

    gfx_3d::Forward3DFrameInput in{};
    in.scene = &scene;
    in.camera = MakeLookCamera({0.0f, 0.0f, 4.0f}, {0.0f, 0.0f, 0.0f});
    in.sun.intensity = 0.0f;
    in.sky = false;
    in.ssao = false;
    in.shadows = false;
    in.clustered_lights = false;
    in.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
    in.post.bloom_enabled = false;
    in.post.vignette_strength = 0.0f;
    in.edit_uniforms = [](gfx_3d::FrameUniforms &u) { u.sky_zenith.a = 0.0f; };

    const auto px = rig.RenderFrames(pipe, in, 1u);
    const MeanRgb dark_side =
        RegionMeanRgb(px, kW, kH, kW / 4u, kH / 2u - 4u, kW / 4u + 8u, kH / 2u + 4u);
    const MeanRgb emit_side =
        RegionMeanRgb(px, kW, kH, 3u * kW / 4u - 8u, kH / 2u - 4u, 3u * kW / 4u, kH / 2u + 4u);
    CHECK(dark_side.Luma() <= 2.0f);
    CHECK(emit_side.Luma() > 150.0f);
    rig.ctx.WaitIdle(*rig.device);
    scene.DestroyAll(*rig.device);
  }

  /* 2. Additive blending (green additive quad over red opaque backdrop). */
  {
    gfx_3d::GpuScene scene;
    const auto quad = scene.UploadMesh(*rig.device, MakeQuadXY(4.0f, 4.0f));
    const auto bg_mat = scene.CreateMaterial({.base_color = {1.0f, 0.0f, 0.0f, 1.0f},
                                              .emissive_strength = 1.5f,
                                              .emissive_color = {1.0f, 0.0f, 0.0f}});
    const auto add_mat = scene.CreateMaterial({.base_color = {0.0f, 1.0f, 0.0f, 1.0f},
                                               .emissive_strength = 1.5f,
                                               .blend_mode = MaterialBlendMode::Additive,
                                               .double_sided = true,
                                               .emissive_color = {0.0f, 1.0f, 0.0f}});
    REQUIRE((quad && bg_mat && add_mat));
    scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {0.0f, 0.0f, -0.5f}),
                  .mesh = *quad,
                  .material = *bg_mat});
    scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {0.0f, 0.0f, 0.0f}),
                  .mesh = *quad,
                  .material = *add_mat});

    gfx_3d::Forward3DFrameInput in{};
    in.scene = &scene;
    in.camera = MakeLookCamera({0.0f, 0.0f, 3.0f}, {0.0f, 0.0f, 0.0f});
    in.sun.intensity = 0.0f;
    in.sky = false;
    in.ssao = false;
    in.shadows = false;
    in.clustered_lights = false;
    in.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
    in.post.bloom_enabled = false;
    in.post.vignette_strength = 0.0f;
    in.edit_uniforms = [](gfx_3d::FrameUniforms &u) { u.sky_zenith.a = 0.0f; };

    const auto px_gpu = rig.RenderFrames(pipe, in, 1u);
    const MeanRgb cg =
        RegionMeanRgb(px_gpu, kW, kH, kW / 2u - 6u, kH / 2u - 6u, kW / 2u + 6u, kH / 2u + 6u);
    CHECK(cg.r > 100.0f);
    CHECK(cg.g > 100.0f);

    in.gpu_culling = false;
    const auto px_cpu = rig.RenderFrames(pipe, in, 1u);
    const MeanRgb cc =
        RegionMeanRgb(px_cpu, kW, kH, kW / 2u - 6u, kH / 2u - 6u, kW / 2u + 6u, kH / 2u + 6u);
    CHECK(cc.r > 100.0f);
    CHECK(cc.g > 100.0f);

    rig.ctx.WaitIdle(*rig.device);
    scene.DestroyAll(*rig.device);
  }

  /* 3. Alpha-clip discards transparent half to show blue backdrop. */
  {
    gfx_3d::GpuScene scene;
    const auto quad = scene.UploadMesh(*rig.device, MakeQuadXY(2.0f, 2.0f));
    const auto clip_mat = scene.CreateMaterial({.base_color = {0.0f, 0.0f, 0.0f, 1.0f},
                                                .albedo_bindless = alpha_tex.bindless_slot,
                                                .emissive_strength = 2.0f,
                                                .sampler_bindless = *samp_slot,
                                                .blend_mode = MaterialBlendMode::AlphaClip,
                                                .alpha_cutoff = 0.5f,
                                                .double_sided = true,
                                                .emissive_color = {1.0f, 1.0f, 0.0f}});
    REQUIRE((quad && clip_mat));
    scene.Submit({.mesh = *quad, .material = *clip_mat});

    gfx_3d::Forward3DFrameInput in{};
    in.scene = &scene;
    in.camera = MakeLookCamera({0.0f, 0.0f, 3.0f}, {0.0f, 0.0f, 0.0f});
    in.sun.intensity = 0.0f;
    in.sky = false;
    in.ssao = false;
    in.shadows = false;
    in.clustered_lights = false;
    in.clear_color = {0.0f, 0.0f, 1.0f, 1.0f};
    in.post.bloom_enabled = false;
    in.post.vignette_strength = 0.0f;
    in.edit_uniforms = [](gfx_3d::FrameUniforms &u) { u.sky_zenith.a = 0.0f; };

    const auto px = rig.RenderFrames(pipe, in, 1u);
    const MeanRgb left =
        RegionMeanRgb(px, kW, kH, kW / 2u - 12u, kH / 2u - 4u, kW / 2u - 4u, kH / 2u + 4u);
    const MeanRgb right =
        RegionMeanRgb(px, kW, kH, kW / 2u + 4u, kH / 2u - 4u, kW / 2u + 12u, kH / 2u + 4u);
    CHECK(left.r > 120.0f);
    CHECK(left.g > 120.0f);
    CHECK(right.b > 120.0f);
    CHECK(right.r < 30.0f);
    rig.ctx.WaitIdle(*rig.device);
    scene.DestroyAll(*rig.device);
  }

  /* 4. IBL + hardware tessellation floor stays solid and lit. */
  {
    gfx_3d::GpuScene scene;
    const auto floor_mesh =
        scene.UploadMesh(*rig.device, assets::MakePlaneMesh(10.0f, 10.0f, 4u, 4u));
    const auto tess_mat = scene.CreateMaterial({.base_color = {0.75f, 0.72f, 0.68f, 1.0f},
                                                .roughness = 0.6f,
                                                .sampler_bindless = *samp_slot,
                                                .height_bindless = height_tex.bindless_slot,
                                                .displacement_scale = 0.25f,
                                                .tessellation_factor = 4.0f});
    REQUIRE((floor_mesh && tess_mat));
    scene.Submit({.mesh = *floor_mesh, .material = *tess_mat});

    gfx_3d::Forward3DFrameInput in{};
    in.scene = &scene;
    in.camera = MakeLookCamera({0.0f, 2.5f, 4.0f}, {0.0f, 0.0f, 0.0f});
    in.sun.intensity = 1.5f;
    in.sky = false;
    in.ssao = false;
    in.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
    in.ibl = gfx_3d::IblInput::From(ibl);
    in.post.bloom_enabled = false;
    in.post.vignette_strength = 0.0f;

    const auto px = rig.RenderFrames(pipe, in, 2u);
    const MeanRgb center =
        RegionMeanRgb(px, kW, kH, kW / 2u - 10u, kH / 2u + 5u, kW / 2u + 10u, kH / 2u + 20u);
    CHECK(center.Luma() > 40.0f);
    rig.ctx.WaitIdle(*rig.device);
    scene.DestroyAll(*rig.device);
  }

  DestroyProceduralIbl(*rig.device, ibl);
  DestroyTexture2D(*rig.device, height_tex);
  DestroyTexture2D(*rig.device, alpha_tex);
  (void)rig.device->Destroy(*samp_res);
  pipe.Destroy();
}

TEST_CASE("VulkanPass: CascadeShadowPass GPU-indirect and CPU-direct cast real shadows") {
  VulkanPassRig rig;
  if (!rig.Open("CascadeShadowPass")) {
    return;
  }

  auto pipe_res = gfx_3d::Forward3DPipeline::Create(
      *rig.device, rig.assets,
      {.clustered_lights = false, .ssao = false, .aa_mode = gfx_3d::AntiAliasingMode::None});
  REQUIRE_MESSAGE(pipe_res.has_value(), (pipe_res.has_value() ? "" : pipe_res.error().message));
  auto &pipe = *pipe_res;

  gfx_3d::GpuScene scene;
  const auto floor_mesh =
      scene.UploadMesh(*rig.device, assets::MakePlaneMesh(16.0f, 16.0f, 1u, 1u));
  const auto box_mesh = scene.UploadMesh(*rig.device, assets::MakeBoxMesh(2.0f, 2.0f, 2.0f));
  const auto grey =
      scene.CreateMaterial({.base_color = {0.8f, 0.8f, 0.8f, 1.0f}, .roughness = 0.9f});
  REQUIRE((floor_mesh && box_mesh && grey));
  scene.Submit({.mesh = *floor_mesh, .material = *grey, .casts_shadow = false});
  scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {0.0f, 3.0f, 0.0f}),
                .mesh = *box_mesh,
                .material = *grey,
                .casts_shadow = true});

  gfx_3d::Forward3DFrameInput in{};
  in.scene = &scene;
  in.camera = MakeLookCamera({0.0f, 4.5f, 8.0f}, {0.0f, 0.0f, 0.0f});
  in.sun.direction = glm::normalize(glm::vec3{0.0f, 1.0f, 0.1f});
  in.sun.intensity = 4.0f;
  in.sky = false;
  in.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
  in.post.bloom_enabled = false;
  in.post.vignette_strength = 0.0f;
  in.edit_uniforms = [](gfx_3d::FrameUniforms &u) { u.sky_zenith.a = 0.05f; };

  /* Test GPU-indirect CSM */
  in.gpu_culling = true;
  const auto px_gpu = rig.RenderFrames(pipe, in, 2u);
  const MeanRgb sh_gpu =
      RegionMeanRgb(px_gpu, kW, kH, kW / 2u - 5u, kH / 2u - 4u, kW / 2u + 5u, kH / 2u + 3u);
  const MeanRgb lit_gpu = RegionMeanRgb(px_gpu, kW, kH, 12u, kH / 2u - 4u, 32u, kH / 2u + 3u);
  CHECK(sh_gpu.Luma() + 15.0f < lit_gpu.Luma());

  /* Test CPU-direct CSM */
  in.gpu_culling = false;
  const auto px_cpu = rig.RenderFrames(pipe, in, 1u);
  const MeanRgb sh_cpu =
      RegionMeanRgb(px_cpu, kW, kH, kW / 2u - 5u, kH / 2u - 4u, kW / 2u + 5u, kH / 2u + 3u);
  const MeanRgb lit_cpu = RegionMeanRgb(px_cpu, kW, kH, 12u, kH / 2u - 4u, 32u, kH / 2u + 3u);
  CHECK(sh_cpu.Luma() + 15.0f < lit_cpu.Luma());

  rig.ctx.WaitIdle(*rig.device);
  pipe.Destroy();
  scene.DestroyAll(*rig.device);
}

TEST_CASE("VulkanPass: DepthVelocity + HZB + Hi-Z occlusion culling") {
  VulkanPassRig rig;
  if (!rig.Open("HZB occlusion culling")) {
    return;
  }

  auto pipe_res = gfx_3d::Forward3DPipeline::Create(
      *rig.device, rig.assets,
      {.clustered_lights = false, .ssao = false, .aa_mode = gfx_3d::AntiAliasingMode::None});
  REQUIRE_MESSAGE(pipe_res.has_value(), (pipe_res.has_value() ? "" : pipe_res.error().message));
  auto &pipe = *pipe_res;

  gfx_3d::GpuScene scene;
  const auto wall = scene.UploadMesh(*rig.device, assets::MakeBoxMesh(4.0f, 4.0f, 0.4f));
  const auto box = scene.UploadMesh(*rig.device, assets::MakeBoxMesh(1.0f, 1.0f, 1.0f));
  const auto grey = scene.CreateMaterial({.base_color = {0.6f, 0.6f, 0.6f, 1.0f}});
  const auto green = scene.CreateMaterial({.base_color = {0.1f, 0.9f, 0.2f, 1.0f}});
  REQUIRE((wall && box && grey && green));
  scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {0.0f, 0.0f, -2.0f}),
                .mesh = *wall,
                .material = *grey});
  scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {0.0f, 0.0f, -6.0f}),
                .mesh = *box,
                .material = *green});
  scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {3.5f, 0.0f, -4.0f}),
                .mesh = *box,
                .material = *green});

  gfx_3d::Forward3DFrameInput in{};
  in.scene = &scene;
  in.camera = MakeLookCamera({0.0f, 0.0f, 3.0f}, {0.5f, 0.0f, -3.0f});
  in.sun.intensity = 2.5f;
  in.sky = false;
  in.post.bloom_enabled = false;
  in.post.vignette_strength = 0.0f;

  const auto px = rig.RenderFrames(pipe, in, 3u);
  CHECK(pipe.Stats().forward.draw_calls > 0u);
  const MeanRgb center =
      RegionMeanRgb(px, kW, kH, kW / 2u - 6u, kH / 2u - 6u, kW / 2u + 6u, kH / 2u + 6u);
  CHECK(center.Luma() > 10.0f);

  rig.ctx.WaitIdle(*rig.device);
  pipe.Destroy();
  scene.DestroyAll(*rig.device);
}

TEST_CASE("VulkanPass: SsaoPass darkens concave corner") {
  VulkanPassRig rig;
  if (!rig.Open("SsaoPass")) {
    return;
  }

  auto pipe_res = gfx_3d::Forward3DPipeline::Create(*rig.device, rig.assets,
                                                    {.shadows = false,
                                                     .clustered_lights = false,
                                                     .ssao = true,
                                                     .aa_mode = gfx_3d::AntiAliasingMode::None});
  REQUIRE_MESSAGE(pipe_res.has_value(), (pipe_res.has_value() ? "" : pipe_res.error().message));
  auto &pipe = *pipe_res;

  gfx_3d::GpuScene scene;
  const auto plane = scene.UploadMesh(*rig.device, assets::MakePlaneMesh(8.0f, 8.0f, 1u, 1u));
  const auto wall = scene.UploadMesh(*rig.device, assets::MakeBoxMesh(8.0f, 4.0f, 0.5f));
  const auto white =
      scene.CreateMaterial({.base_color = {0.85f, 0.85f, 0.85f, 1.0f}, .roughness = 0.9f});
  REQUIRE((plane && wall && white));
  scene.Submit({.mesh = *plane, .material = *white});
  scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {0.0f, 2.0f, -1.0f}),
                .mesh = *wall,
                .material = *white});

  gfx_3d::Forward3DFrameInput in{};
  in.scene = &scene;
  in.camera = MakeLookCamera({0.0f, 1.2f, 3.0f}, {0.0f, 0.3f, -1.0f});
  in.sun.intensity = 0.0f;
  in.sky = false;
  in.post.bloom_enabled = false;
  in.post.vignette_strength = 0.0f;
  in.edit_uniforms = [](gfx_3d::FrameUniforms &u) { u.sky_zenith.a = 0.8f; };

  in.ssao = false;
  const auto px_off = rig.RenderFrames(pipe, in, 2u);
  in.ssao = true;
  in.ssao_strength = 1.0f;
  in.ssao_settings.intensity = 2.0f;
  in.ssao_settings.radius = 0.9f;
  const auto px_on = rig.RenderFrames(pipe, in, 2u);

  const MeanRgb crease_off =
      RegionMeanRgb(px_off, kW, kH, kW / 2u - 12u, kH / 2u - 4u, kW / 2u + 12u, kH / 2u + 14u);
  const MeanRgb crease_on =
      RegionMeanRgb(px_on, kW, kH, kW / 2u - 12u, kH / 2u - 4u, kW / 2u + 12u, kH / 2u + 14u);
  CHECK(crease_on.Luma() + 3.0f < crease_off.Luma());

  rig.ctx.WaitIdle(*rig.device);
  pipe.Destroy();
  scene.DestroyAll(*rig.device);
}

TEST_CASE("VulkanPass: ClusteredLightingPass point and spot lights") {
  VulkanPassRig rig;
  if (!rig.Open("ClusteredLightingPass")) {
    return;
  }

  auto pipe_res = gfx_3d::Forward3DPipeline::Create(*rig.device, rig.assets,
                                                    {.shadows = false,
                                                     .clustered_lights = true,
                                                     .ssao = false,
                                                     .aa_mode = gfx_3d::AntiAliasingMode::None});
  REQUIRE_MESSAGE(pipe_res.has_value(), (pipe_res.has_value() ? "" : pipe_res.error().message));
  auto &pipe = *pipe_res;

  gfx_3d::GpuScene scene;
  const auto floor_mesh =
      scene.UploadMesh(*rig.device, assets::MakePlaneMesh(24.0f, 24.0f, 1u, 1u));
  const auto white =
      scene.CreateMaterial({.base_color = {0.9f, 0.9f, 0.9f, 1.0f}, .roughness = 0.8f});
  REQUIRE((floor_mesh && white));
  scene.Submit({.mesh = *floor_mesh, .material = *white});

  const std::array<gfx_3d::GpuLight, 2> lights = {
      gfx_3d::GpuLight::Point({-2.5f, 1.2f, 0.0f}, 3.5f, {1.0f, 0.0f, 0.0f}, 12.0f, 0.1f),
      gfx_3d::GpuLight::Spot({2.5f, 2.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 4.5f, {0.0f, 0.2f, 1.0f},
                             25.0f, 0.35f, 0.65f, 0.1f),
  };

  gfx_3d::Forward3DFrameInput in{};
  in.scene = &scene;
  in.camera = MakeLookCamera({0.0f, 4.0f, 6.0f}, {0.0f, 0.0f, 0.0f});
  in.sun.intensity = 0.0f;
  in.lights = lights;
  in.sky = false;
  in.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
  in.post.bloom_enabled = false;
  in.post.vignette_strength = 0.0f;
  in.edit_uniforms = [](gfx_3d::FrameUniforms &u) { u.sky_zenith.a = 0.0f; };

  const auto px = rig.RenderFrames(pipe, in, 2u);
  const MeanRgb left =
      RegionMeanRgb(px, kW, kH, kW / 4u - 6u, kH / 2u - 4u, kW / 4u + 6u, kH / 2u + 8u);
  const MeanRgb right =
      RegionMeanRgb(px, kW, kH, 3u * kW / 4u - 6u, kH / 2u - 4u, 3u * kW / 4u + 6u, kH / 2u + 8u);
  const MeanRgb far_corner = RegionMeanRgb(px, kW, kH, 2u, 2u, 12u, 12u);
  CHECK(left.r > left.g + 40.0f);
  CHECK(left.r > left.b + 40.0f);
  CHECK(right.b > right.r + 40.0f);
  CHECK(right.b > right.g + 40.0f);
  CHECK(std::max({far_corner.r, far_corner.g, far_corner.b}) <= 5.0f);

  rig.ctx.WaitIdle(*rig.device);
  pipe.Destroy();
  scene.DestroyAll(*rig.device);
}

#if defined(MOSAIC_VULKAN_PASSES_HAS_ANIM_GFX) && MOSAIC_VULKAN_PASSES_HAS_ANIM_GFX
TEST_CASE("VulkanPass: GpuSkinningPass deforms geometry and exposes prev VB slot") {
  VulkanPassRig rig;
  if (!rig.Open("GpuSkinningPass")) {
    return;
  }

  auto pipe_res = gfx_3d::Forward3DPipeline::Create(*rig.device, rig.assets,
                                                    {.shadows = false,
                                                     .clustered_lights = false,
                                                     .ssao = false,
                                                     .aa_mode = gfx_3d::AntiAliasingMode::None});
  REQUIRE(pipe_res.has_value());
  auto skin_pass_res = anim_gfx::GpuSkinningPass::Create(*rig.device, rig.assets);
  REQUIRE_MESSAGE(skin_pass_res.has_value(),
                  (skin_pass_res.has_value() ? "" : skin_pass_res.error().message));

  assets::LoadedMesh box = assets::MakeBoxMesh(1.4f, 1.4f, 1.4f);
  std::vector<assets::MeshSkinWeight> weights(box.vertices.size());
  for (auto &w : weights) {
    w.joints[0] = 0u;
    w.weights[0] = 255u;
  }
  anim_gfx::GpuSkinnedMesh skinned;
  REQUIRE(skinned.Create(*rig.device, box.vertices, weights, box.indices, 4u).has_value());

  gfx_3d::GpuScene scene;
  const auto mesh_handle = scene.RegisterExternalMesh({
      .vertex_buffer = skinned.SkinnedVertexBuffer(),
      .index_buffer = skinned.IndexBuffer(),
      .vertex_count = skinned.VertexCount(),
      .index_count = skinned.IndexCount(),
      .aabb_min = {-5.0f, -2.0f, -2.0f},
      .aabb_max = {5.0f, 2.0f, 2.0f},
      .owns_buffers = false,
  });
  const auto mat = scene.CreateMaterial({.base_color = {0.9f, 0.4f, 0.1f, 1.0f}});
  REQUIRE((mesh_handle && mat));

  auto run_skin_frame = [&](const glm::mat4 &bone0) {
    const std::array<glm::mat4, 4> palette = {bone0, glm::mat4{1.0f}, glm::mat4{1.0f},
                                              glm::mat4{1.0f}};
    auto frame = rig.ctx.BeginFrame(*rig.device);
    REQUIRE(frame.has_value());
    const std::array<anim_gfx::GpuSkinningEntry, 1> entries = {
        anim_gfx::GpuSkinningEntry{.mesh = &skinned, .bone_matrices = palette}};
    const auto reads = skin_pass_res->AddToGraph(*frame, {.entries = entries});
    REQUIRE(reads.size() == 1u);
    REQUIRE(scene
                .SetExternalMeshVertexBuffer(*mesh_handle, skinned.SkinnedVertexBuffer(),
                                             skinned.SkinnedVertexBufferSlot())
                .has_value());
    scene.ClearQueue();
    scene.Submit({.mesh = *mesh_handle,
                  .material = *mat,
                  .prev_skinned_vb_slot = skinned.PreviousSkinnedVertexSlot()});

    gfx_3d::Forward3DFrameInput in{};
    in.scene = &scene;
    in.camera = MakeLookCamera({0.0f, 0.0f, 6.0f}, {0.0f, 0.0f, 0.0f});
    in.sun.intensity = 3.0f;
    in.sky = false;
    in.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
    in.geometry_reads = reads;
    in.post.bloom_enabled = false;
    in.post.vignette_strength = 0.0f;
    in.output = frame->Target("SkinOut", rhi::Format::R8G8B8A8_UNORM, 0u, 0u, kOutputUsage);
    REQUIRE(pipe_res->AddToGraph(*frame, in).has_value());

    FrameCapture capture;
    REQUIRE(capture.AddToGraph(*rig.device, *frame, in.output).has_value());
    REQUIRE(rig.ctx.EndFrame(*rig.device, *frame).has_value());
    const auto img = capture.Read();
    REQUIRE(img.has_value());
    const auto rgba = ToRgba8(*img);
    REQUIRE(rgba.has_value());
    return *rgba;
  };

  const auto f1 = run_skin_frame(glm::mat4{1.0f});
  const auto f2 = run_skin_frame(glm::translate(glm::mat4{1.0f}, {2.5f, 0.0f, 0.0f}));
  CHECK(skinned.PreviousSkinnedVertexSlot() != 0u);
  CHECK(CountDiffPixels(f1, f2, 20) > 100u);

  rig.ctx.WaitIdle(*rig.device);
  skinned.Destroy(*rig.device);
  skin_pass_res->Destroy();
  pipe_res->Destroy();
  scene.DestroyAll(*rig.device);
}
#endif

TEST_CASE("VulkanPass: SkyDomePass and DebugDraw") {
  VulkanPassRig rig;
  if (!rig.Open("SkyDome and DebugDraw")) {
    return;
  }

  auto pipe_res = gfx_3d::Forward3DPipeline::Create(*rig.device, rig.assets,
                                                    {.shadows = false,
                                                     .clustered_lights = false,
                                                     .ssao = false,
                                                     .sky = true,
                                                     .debug_draw = true,
                                                     .aa_mode = gfx_3d::AntiAliasingMode::None});
  REQUIRE(pipe_res.has_value());
  auto &pipe = *pipe_res;

  gfx_3d::GpuScene scene;
  gfx_3d::Forward3DFrameInput in{};
  in.scene = &scene;
  in.camera = MakeLookCamera({0.0f, 1.5f, 4.0f}, {0.0f, 2.0f, 0.0f});
  in.sky = true;
  in.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
  in.post.bloom_enabled = false;
  in.post.vignette_strength = 0.0f;

  pipe.Debug().Clear();
  pipe.Debug().AddLine({-2.0f, 2.0f, 0.0f}, {2.0f, 2.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f});

  const auto px = rig.RenderFrames(pipe, in, 1u);
  const MeanRgb sky_top = RegionMeanRgb(px, kW, kH, 4u, 4u, 24u, 16u);
  CHECK(sky_top.Luma() > 10.0f);

  u32 green_line_px = 0u;
  for (u32 y = 0u; y < kH; ++y) {
    for (u32 x = kW / 4u; x < 3u * kW / 4u; ++x) {
      const PixelRgba p = SampleRgba(px, kW, kH, x, y);
      if (p.g > p.r + 60 && p.g > p.b + 40) {
        ++green_line_px;
      }
    }
  }
  CHECK(green_line_px > 10u);

  rig.ctx.WaitIdle(*rig.device);
  pipe.Destroy();
  scene.DestroyAll(*rig.device);
}

TEST_CASE("VulkanPass: HdrPostProcessPass modes (ACES, AgX, Bloom, FXAA+CAS+Grain, TAA, MSAA4x)") {
  VulkanPassRig rig;
  if (!rig.Open("HdrPostProcessPass modes")) {
    return;
  }

  auto pipe_res = gfx_3d::Forward3DPipeline::Create(
      *rig.device, rig.assets, {.shadows = false, .clustered_lights = false, .ssao = false});
  REQUIRE_MESSAGE(pipe_res.has_value(), (pipe_res.has_value() ? "" : pipe_res.error().message));
  auto &pipe = *pipe_res;

  gfx_3d::GpuScene scene;
  const auto box = scene.UploadMesh(*rig.device, assets::MakeBoxMesh(1.4f, 1.4f, 1.4f));
  const auto hot = scene.CreateMaterial({.base_color = {0.0f, 0.0f, 0.0f, 1.0f},
                                         .emissive_strength = 10.0f,
                                         .emissive_color = {1.0f, 0.35f, 0.05f}});
  REQUIRE((box && hot));
  scene.Submit({.mesh = *box, .material = *hot});

  gfx_3d::Forward3DFrameInput in{};
  in.scene = &scene;
  in.camera = MakeLookCamera({0.0f, 0.0f, 4.0f}, {0.0f, 0.0f, 0.0f});
  in.sun.intensity = 0.0f;
  in.sky = false;
  in.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
  in.post.vignette_strength = 0.0f;
  in.edit_uniforms = [](gfx_3d::FrameUniforms &u) { u.sky_zenith.a = 0.0f; };

  /* ACES vs AgX + Bloom on/off */
  in.aa_mode = gfx_3d::AntiAliasingMode::None;
  in.post.bloom_enabled = false;
  in.post.tonemap_mode = gfx_3d::ToneMapMode::Aces;
  const auto px_aces = rig.RenderFrames(pipe, in, 1u);

  in.post.tonemap_mode = gfx_3d::ToneMapMode::Agx;
  const auto px_agx = rig.RenderFrames(pipe, in, 1u);
  CHECK(CountDiffPixels(px_aces, px_agx, 8) > 50u);

  in.post.tonemap_mode = gfx_3d::ToneMapMode::Aces;
  in.post.bloom_enabled = true;
  in.post.bloom_intensity = 0.6f;
  in.post.bloom_threshold = 0.8f;
  const auto px_bloom = rig.RenderFrames(pipe, in, 1u);
  const MeanRgb halo_off =
      RegionMeanRgb(px_aces, kW, kH, kW / 2u + 24u, kH / 2u - 4u, kW / 2u + 34u, kH / 2u + 4u);
  const MeanRgb halo_on =
      RegionMeanRgb(px_bloom, kW, kH, kW / 2u + 24u, kH / 2u - 4u, kW / 2u + 34u, kH / 2u + 4u);
  CHECK(halo_on.Luma() > halo_off.Luma() + 3.0f);

  /* FXAA 3.11 + CAS + film grain regression check */
  in.aa_mode = gfx_3d::AntiAliasingMode::Fxaa;
  in.post.bloom_enabled = false;
  in.post.sharpen_strength = 0.5f;
  in.post.grain_strength = 0.0f;
  const auto px_fxaa_clean = rig.RenderFrames(pipe, in, 1u);

  in.post.grain_strength = 0.18f;
  const auto px_fxaa_grain = rig.RenderFrames(pipe, in, 1u);
  CHECK(CountDiffPixels(px_fxaa_clean, px_fxaa_grain, 5) > 100u);

  /* TAA multi-frame convergence */
  in.aa_mode = gfx_3d::AntiAliasingMode::Taa;
  in.post.grain_strength = 0.0f;
  in.post.sharpen_strength = 0.0f;
  in.reset_history = true;
  (void)rig.RenderFrames(pipe, in, 1u);
  in.reset_history = false;
  in.camera = MakeLookCamera({0.15f, 0.0f, 4.0f}, {0.0f, 0.0f, 0.0f});
  const auto px_taa = rig.RenderFrames(pipe, in, 2u);
  CHECK(
      RegionMeanRgb(px_taa, kW, kH, kW / 2u - 6u, kH / 2u - 6u, kW / 2u + 6u, kH / 2u + 6u).Luma() >
      100.0f);

  /* MSAA 4x resolve */
  in.aa_mode = gfx_3d::AntiAliasingMode::Msaa4x;
  const auto px_msaa = rig.RenderFrames(pipe, in, 1u);
  CHECK(RegionMeanRgb(px_msaa, kW, kH, kW / 2u - 6u, kH / 2u - 6u, kW / 2u + 6u, kH / 2u + 6u)
            .Luma() > 100.0f);

  rig.ctx.WaitIdle(*rig.device);
  pipe.Destroy();
  scene.DestroyAll(*rig.device);
}

TEST_CASE("VulkanPass: Two pipelines in one frame draw what each draws alone") {
  VulkanPassRig rig;
  if (!rig.Open("Two pipelines in one frame")) {
    return;
  }

  gfx_3d::GpuScene scene;
  const auto box = scene.UploadMesh(*rig.device, assets::MakeBoxMesh(1.0f, 1.0f, 1.0f));
  const auto floor = scene.UploadMesh(*rig.device, assets::MakeBoxMesh(8.0f, 0.2f, 8.0f));
  const auto red = scene.CreateMaterial({.base_color = {0.8f, 0.2f, 0.1f, 1.0f}});
  const auto grey = scene.CreateMaterial({.base_color = {0.6f, 0.6f, 0.6f, 1.0f}});
  REQUIRE((box && floor && red && grey));
  scene.Submit({.mesh = *box, .material = *red});
  scene.Submit({.model = glm::translate(glm::mat4{1.0f}, {0.0f, -0.7f, 0.0f}),
                .mesh = *floor,
                .material = *grey});

  struct View {
    const char *prefix;
    u32 width;
    u32 height;
    glm::vec3 eye;
  };
  const std::array views = {View{"vp0_", 200u, 112u, {2.0f, 1.5f, 3.0f}},
                            View{"vp1_", 96u, 128u, {-3.0f, 2.5f, 1.0f}}};

  /* Renders the listed views for a few frames, so that history takes part, and returns the last
     picture of each. */
  const auto render = [&](std::span<const View> shown) {
    std::vector<gfx_3d::Forward3DPipeline> pipelines;
    std::vector<FrameCapture> captures(shown.size());
    for (size_t i = 0u; i < shown.size(); ++i) {
      auto created = gfx_3d::Forward3DPipeline::Create(*rig.device, rig.assets, {});
      REQUIRE_MESSAGE(created.has_value(), (created.has_value() ? "" : created.error().message));
      pipelines.push_back(std::move(*created));
    }
    constexpr u32 kFrames = 4u;
    for (u32 n = 0u; n < kFrames; ++n) {
      auto frame = rig.ctx.BeginFrame(*rig.device);
      REQUIRE(frame.has_value());
      for (size_t i = 0u; i < shown.size(); ++i) {
        const View &view = shown[i];
        gfx_3d::Forward3DFrameInput in{};
        in.scene = &scene;
        in.camera = MakeLookCamera(view.eye, {0.0f, 0.0f, 0.0f});
        in.camera.proj = gfx_3d::ReverseZPerspective(
            in.camera.fovy_rad, static_cast<f32>(view.width) / static_cast<f32>(view.height),
            in.camera.near_z, in.camera.far_z);
        in.sun.direction = {0.4f, 1.0f, 0.3f};
        in.sun.intensity = 3.0f;
        in.target_prefix = view.prefix;
        in.output = frame->Target(std::string(view.prefix) + "Picture", rhi::Format::R8G8B8A8_UNORM,
                                  view.width, view.height, kOutputUsage);
        const auto added = pipelines[i].AddToGraph(*frame, in);
        REQUIRE_MESSAGE(added.has_value(), (added.has_value() ? "" : added.error().message));
        if (n + 1u == kFrames) {
          const auto scope = frame->BeginView(view.prefix, view.width, view.height);
          REQUIRE(captures[i].AddToGraph(*rig.device, *frame, in.output).has_value());
        }
      }
      const auto ended = rig.ctx.EndFrame(*rig.device, *frame);
      REQUIRE_MESSAGE(ended.has_value(), (ended.has_value() ? "" : ended.error().message));
    }
    std::vector<std::vector<u8>> pictures;
    for (FrameCapture &capture : captures) {
      const auto image = capture.Read();
      REQUIRE(image.has_value());
      const auto rgba = ToRgba8(*image);
      REQUIRE(rgba.has_value());
      pictures.push_back(*rgba);
    }
    rig.ctx.WaitIdle(*rig.device);
    return pictures;
  };

  const auto together = render(views);
  for (size_t i = 0u; i < views.size(); ++i) {
    const auto alone = render(std::span(views).subspan(i, 1u));
    REQUIRE(together[i].size() == static_cast<size_t>(views[i].width) * views[i].height * 4u);
    REQUIRE(alone[0].size() == together[i].size());
    CHECK(CountDiffPixels(together[i], alone[0], 1) == 0u);
    const MeanRgb center = RegionMeanRgb(alone[0], views[i].width, views[i].height,
                                         views[i].width / 2u - 6u, views[i].height / 2u - 6u,
                                         views[i].width / 2u + 6u, views[i].height / 2u + 6u);
    CHECK(center.r > center.b + 20.0f); /* the red box, not an empty picture */
  }
  scene.DestroyAll(*rig.device);
}

TEST_CASE("VulkanPass: Renderer2DPass and HudRenderer (sprite, tilemap, particles, 9-slice, "
          "scissor)") {
  VulkanPassRig rig;
  if (!rig.Open("Renderer2D and HudRenderer")) {
    return;
  }

  auto pass_res = gfx_2d::Renderer2DPass::Create(*rig.device, rig.assets,
                                                 {.target_format = rhi::Format::R8G8B8A8_UNORM});
  REQUIRE_MESSAGE(pass_res.has_value(), (pass_res.has_value() ? "" : pass_res.error().message));
  auto &pass = *pass_res;

  std::vector<u8> green_tex_px(8u * 8u * 4u, 0u);
  for (size_t i = 0u; i < green_tex_px.size(); i += 4u) {
    green_tex_px[i + 1u] = 255u;
    green_tex_px[i + 3u] = 255u;
  }
  GpuTexture2D sprite_tex =
      rig.UploadRgba(8u, 8u, green_tex_px, rhi::Format::R8G8B8A8_UNORM_SRGB, false);
  auto samp = CreateLinearClampSampler(*rig.device);
  REQUIRE(samp.has_value());
  auto samp_slot = rig.device->GetBindlessIndex(*samp, rhi::DescriptorTable::Sampler);
  REQUIRE(samp_slot.has_value());

  ecs::World world;
  {
    const ecs::Entity e = world.Create();
    auto &tf = world.Add<ecs::TransformComponent>(e);
    tf.position = {10.0f, 10.0f, 0.0f};
    auto &sp = world.Add<ecs::SpriteComponent>(e);
    sp.size = {24.0f, 24.0f};
    sp.tex_slot = rhi::BindlessSlot{static_cast<i32>(sprite_tex.bindless_slot)};
  }
  {
    const ecs::Entity e = world.Create();
    auto &tm = world.Add<ecs::TilemapComponent>(e);
    tm.grid_w = 2;
    tm.grid_h = 2;
    tm.columns = 1;
    tm.rows = 1;
    tm.tile_size_px = {10.0f, 10.0f};
    tm.tiles = {0, -1, -1, 0};
    tm.world_offset = {1.0f, 1.5f};
    tm.pixels_per_unit = 32.0f;
    tm.tex_slot = rhi::BindlessSlot{static_cast<i32>(sprite_tex.bindless_slot)};
  }
  {
    const ecs::Entity e = world.Create();
    auto &tf = world.Add<ecs::TransformComponent>(e);
    tf.position = {45.0f, 45.0f, 0.0f};
    auto &em = world.Add<ecs::ParticleEmitterComponent>(e);
    em.color = {1.0f, 0.8f, 0.2f};
    em.additive = true;
    em.spawn_rate = 60.0f;
    gfx_2d::StepParticles2D(world, 0.1f);
  }
  {
    const ecs::Entity e = world.Create();
    auto &p = world.Add<ecs::PanelComponent>(e);
    p.position = {90.0f, 10.0f};
    p.size_px = {40.0f, 30.0f};
    p.bg_color = {1.0f, 1.0f, 1.0f, 1.0f};
    p.nine_slice = 2.0f;
    p.tex_size_px = {8.0f, 8.0f};
    p.tex_slot = sprite_tex.bindless_slot;
  }

  FrameCapture capture;
  auto frame = rig.ctx.BeginFrame(*rig.device);
  REQUIRE(frame.has_value());
  const GraphHandle target =
      frame->Target("Vulkan2DOut", rhi::Format::R8G8B8A8_UNORM, 0u, 0u, kOutputUsage);
  (void)pass.AddToGraph(*frame, {.target = target,
                                 .world = &world,
                                 .clear_color = {0.0f, 0.0f, 0.0f, 1.0f},
                                 .scene = {.default_sampler_slot = *samp_slot},
                                 .overlay_hook = [](HudRenderer &hud) {
                                   hud.PushScissor(0, 0, kW / 2u, kH);
                                   hud.DrawRect(kW / 2u - 16.0f, 60.0f, 32.0f, 20.0f,
                                                {1.0f, 0.0f, 0.0f, 1.0f});
                                   hud.PopScissor();
                                   hud.DrawText(4.0f, 76.0f, 1.0f, "OK", {1.0f, 1.0f, 1.0f, 1.0f});
                                 }});
  REQUIRE(capture.AddToGraph(*rig.device, *frame, target).has_value());
  REQUIRE(rig.ctx.EndFrame(*rig.device, *frame).has_value());
  const auto img = capture.Read();
  REQUIRE(img.has_value());
  const auto rgba = ToRgba8(*img);
  REQUIRE(rgba.has_value());

  const MeanRgb inside_scissor =
      RegionMeanRgb(*rgba, kW, kH, kW / 2u - 12u, 64u, kW / 2u - 2u, 74u);
  const MeanRgb outside_scissor =
      RegionMeanRgb(*rgba, kW, kH, kW / 2u + 2u, 64u, kW / 2u + 14u, 74u);
  const MeanRgb sprite_px = RegionMeanRgb(*rgba, kW, kH, 14u, 14u, 28u, 28u);
  CHECK(inside_scissor.r > 200.0f);
  CHECK(outside_scissor.r < 10.0f);
  CHECK(sprite_px.g > 150.0f);

  rig.ctx.WaitIdle(*rig.device);
  DestroyTexture2D(*rig.device, sprite_tex);
  (void)rig.device->Destroy(*samp);
  pass.Destroy();
}

} /* namespace */
