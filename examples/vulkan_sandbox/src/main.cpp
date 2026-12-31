#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/platform.hpp>
#include <mosaic/platform/window.hpp>
#include <mosaic/rhi/renderdoc_hook.hpp>
#include <mosaic/rhi/rhi_device.hpp>
#include <mosaic/ecs/transforms.hpp>

#include "../../common/debug_build.hpp"

namespace {

struct alignas(16) PushData {
  glm::mat4 mvp;
  glm::vec4 light_dir_local;
  glm::vec4 base_color;
  glm::vec4 view_dir_local;
};
static_assert(sizeof(PushData) == 112);

struct BodyVisual {
  glm::vec3 velocity{};
  glm::vec3 spin{};
  glm::vec4 color{0.8f, 0.8f, 0.8f, 0.35f};
  bool is_floor = false;
};

void WaitDeviceIdle(mosaic::rhi::RhiDevice &device) noexcept {
  for (const auto queue : {mosaic::rhi::QueueType::Graphics, mosaic::rhi::QueueType::Compute,
                           mosaic::rhi::QueueType::Transfer}) {
    if (auto pt = device.Signal(queue); pt) {
      (void)device.Wait(*pt);
    }
  }
  (void)device.CollectGarbage();
}

/* RAII guard ensuring App::Shutdown() executes after platform teardown on all return paths. */
struct AppShutdownGuard {
  mosaic::App &app;
  ~AppShutdownGuard() { (void)app.Shutdown(); }
};

/* Owns platform, window, RhiDevice, swapchain, and GPU resources so normal exit and
 * every early-return error path unwind in strict reverse order:
 *   WaitDeviceIdle -> GPU resources -> swapchain -> CollectGarbage -> RhiDevice -> window ->
 * platform. */
struct SandboxContext {
  bool platform_initialized = false;
  mosaic::window::WindowHandle win{};
  std::unique_ptr<mosaic::rhi::RhiDevice> device;
  mosaic::rhi::SwapchainHandle swapchain{};
  mosaic::rhi::BufferHandle vb{};
  mosaic::rhi::BufferHandle ib{};
  mosaic::rhi::TextureHandle depth_tex{};
  mosaic::gfx::ShaderPipeline pipeline{};

  SandboxContext() = default;
  SandboxContext(const SandboxContext &) = delete;
  SandboxContext &operator=(const SandboxContext &) = delete;

  void Shutdown() noexcept {
    if (device) {
      WaitDeviceIdle(*device);
      pipeline.Destroy(*device);
      if (depth_tex) {
        (void)device->Destroy(depth_tex);
        depth_tex = {};
      }
      if (ib) {
        (void)device->Destroy(ib);
        ib = {};
      }
      if (vb) {
        (void)device->Destroy(vb);
        vb = {};
      }
      if (swapchain) {
        (void)device->Destroy(swapchain);
        swapchain = {};
      }
      (void)device->CollectGarbage();
      device.reset();
    }
    if (win.IsValid()) {
      mosaic::window::Close(win);
      win = {};
    }
    if (platform_initialized) {
      mosaic::platform::Shutdown();
      platform_initialized = false;
    }
  }

  ~SandboxContext() { Shutdown(); }
};

std::string ResolveSandboxContentDir(const char *argv0) {
  auto probe = [](const std::filesystem::path &candidate) -> bool {
    std::error_code ec;
    return !candidate.empty() && std::filesystem::is_directory(candidate, ec) && !ec;
  };
  if (const std::filesystem::path cwd_path("content/sandbox"); probe(cwd_path))
    return std::string(mosaic::PathArg(cwd_path).Utf8());
  if (argv0 && argv0[0] != '\0') {
    std::error_code ec;
    const std::filesystem::path exe_path =
        std::filesystem::absolute(std::filesystem::path(argv0), ec);
    if (!ec && exe_path.has_parent_path()) {
      const std::filesystem::path exe_rel = exe_path.parent_path() / "content" / "sandbox";
      if (probe(exe_rel))
        return std::string(mosaic::PathArg(exe_rel).Utf8());
    }
  }
  if (const std::filesystem::path bin_path("bin/content/sandbox"); probe(bin_path))
    return std::string(mosaic::PathArg(bin_path).Utf8());
  return "content/sandbox";
}

void SpawnScene(mosaic::ecs::World &world, u32 &seed) {
  auto next_f = [&seed]() -> f32 {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<f32>((seed >> 8) & 0xFFFFu) / 65535.0f;
  };

  /* Ground platform */
  {
    const auto e = world.Create();
    auto &tr = world.Add<mosaic::ecs::TransformComponent>(e);
    tr.position = {0.0f, -0.25f, 0.0f};
    tr.scale = {18.0f, 0.5f, 18.0f};
    world.Add<mosaic::ecs::WorldTransformComponent>(e);
    world.Add<BodyVisual>(e, BodyVisual{
                                 .velocity = {},
                                 .spin = {},
                                 .color = {0.22f, 0.25f, 0.30f, 0.15f},
                                 .is_floor = true,
                             });
  }

  /* 27 dynamic bouncing & spinning 3D cubes */
  for (int i = 0; i < 27; ++i) {
    const f32 angle = static_cast<f32>(i) * 0.65f;
    const f32 ring = 1.8f + static_cast<f32>(i % 5) * 1.15f;
    const auto e = world.Create();
    auto &tr = world.Add<mosaic::ecs::TransformComponent>(e);
    tr.position = {std::cos(angle) * ring, 1.5f + static_cast<f32>(i) * 0.35f,
                   std::sin(angle) * ring};
    const f32 s = 0.55f + next_f() * 0.55f;
    tr.scale = {s, s, s};
    world.Add<mosaic::ecs::WorldTransformComponent>(e);
    world.Add<BodyVisual>(
        e, BodyVisual{
               .velocity = {(next_f() - 0.5f) * 2.5f, 1.0f + next_f() * 3.0f,
                            (next_f() - 0.5f) * 2.5f},
               .spin = {0.7f + next_f() * 2.0f, 0.9f + next_f() * 2.2f, 0.5f + next_f() * 1.8f},
               .color = {0.25f + 0.70f * next_f(), 0.25f + 0.70f * next_f(),
                         0.25f + 0.70f * next_f(), 0.55f},
               .is_floor = false,
           });
  }
}

void SpawnOneCube(mosaic::ecs::World &world, u32 &seed, const glm::vec3 &origin) {
  auto next_f = [&seed]() -> f32 {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<f32>((seed >> 8) & 0xFFFFu) / 65535.0f;
  };
  const auto e = world.Create();
  auto &tr = world.Add<mosaic::ecs::TransformComponent>(e);
  tr.position = origin;
  const f32 s = 0.5f + next_f() * 0.6f;
  tr.scale = {s, s, s};
  world.Add<mosaic::ecs::WorldTransformComponent>(e);
  world.Add<BodyVisual>(
      e,
      BodyVisual{
          .velocity = {(next_f() - 0.5f) * 5.0f, 4.5f + next_f() * 3.5f, (next_f() - 0.5f) * 5.0f},
          .spin = {1.0f + next_f() * 3.0f, 1.0f + next_f() * 3.0f, 1.0f + next_f() * 3.0f},
          .color = {0.3f + 0.7f * next_f(), 0.3f + 0.7f * next_f(), 0.3f + 0.7f * next_f(), 0.65f},
          .is_floor = false,
      });
}

} /* namespace */

int main(int argc, char **argv) {
  mosaic::AppConfig cfg{};
  cfg.target_fps = 120.0;
  mosaic::RuntimeHostConfig host_cfg{};
  auto cli = mosaic::ParseAppCliArgs(argc, argv, cfg);
  if (cli)
    cli = mosaic::ParseRuntimeHostCliArgs(argc, argv, host_cfg);
  if (!cli) {
    std::fprintf(stderr, "CLI error: %s\n", cli.error().message.c_str());
    return 1;
  }
  auto app_res = mosaic::App::Create(cfg);
  if (!app_res) {
    std::fprintf(stderr, "App::Create failed: %s\n", app_res.error().message.c_str());
    return 1;
  }
  mosaic::App app = std::move(*app_res);
  AppShutdownGuard app_guard{app};
  mosaic::rhi::RenderDocHook renderdoc = mosaic::rhi::RenderDocHook::TryAttach();

  SandboxContext ctx{};
  /* Declared after ctx, so it goes before the device does. */
  mosaic::gfx::ScreenshotOption screenshot;
  if (auto r = screenshot.ParseArgs(argc, argv); !r) {
    std::fprintf(stderr, "CLI error: %s\n", r.error().message.c_str());
    return 1;
  }

  if (!mosaic::platform::Initialize()) {
    std::fprintf(stderr, "Platform initialize failed\n");
    return 1;
  }
  ctx.platform_initialized = true;

  ctx.win = mosaic::window::Open({
      .title = "Mosaic Engine - Vulkan 1.4 Sandbox (WASD: Orbit, Q/E: Height, Space: Spawn, R: "
               "Reset, ESC: Quit)",
      .width = 1280,
      .height = 720,
      .flags = mosaic::window::Flags::Resizable,
  });
  if (!ctx.win.IsValid()) {
    std::fprintf(stderr, "Window open failed\n");
    return 1;
  }

  auto dev_res =
      mosaic::rhi::RhiDevice::Create({.presentation_window = ctx.win, .validation = kDebugBuild});
  if (!dev_res) {
    std::fprintf(stderr, "RhiDevice::Create failed: %s\n", dev_res.error().message.c_str());
    return 1;
  }
  ctx.device = std::move(*dev_res);
  auto &rhi = *ctx.device;

  u32 sw_w = mosaic::window::GetWidth(ctx.win);
  u32 sw_h = mosaic::window::GetHeight(ctx.win);
  auto sw_res = rhi.CreateSwapchain({.width = sw_w, .height = sw_h, .vsync = true});
  if (!sw_res) {
    std::fprintf(stderr, "CreateSwapchain failed: %s\n", sw_res.error().message.c_str());
    return 1;
  }
  ctx.swapchain = *sw_res;

  /* Load compiled Slang SPIR-V shaders via mosaic::Assets */
  mosaic::Assets assets;
  const std::string content_dir = ResolveSandboxContentDir(argc > 0 ? argv[0] : nullptr);
  if (auto r = assets.MountPack(content_dir); !r) {
    std::fprintf(stderr, "MountPack(%s) failed: %s\n", content_dir.c_str(),
                 r.error().message.c_str());
    return 1;
  }
  /* A rebuilt shader (cmake --build . --target mosaic_shader_sandbox) takes effect while the
     sandbox runs. */
  mosaic::gfx::ShaderHotReloader reloader;
  if (auto r = reloader.WatchDirectory(std::filesystem::path(content_dir) / "shaders"); !r) {
    std::fprintf(stderr, "Shader hot reload is off: %s\n", r.error().message.c_str());
  }

  /* Upload cube vertex & index buffers */
  const mosaic::assets::LoadedMesh cube = mosaic::assets::MakeBoxMesh();
  const auto cube_vertices = std::as_bytes(std::span{cube.vertices});
  const auto cube_indices = std::as_bytes(std::span{cube.indices});
  auto vb_res = rhi.CreateBuffer({.size = cube_vertices.size(),
                                  .usage = mosaic::rhi::BufferUsage::Vertex,
                                  .memory = mosaic::rhi::MemoryAccess::Upload});
  if (!vb_res) {
    std::fprintf(stderr, "CreateBuffer(Vertex) failed: %s\n", vb_res.error().message.c_str());
    return 1;
  }
  ctx.vb = *vb_res;

  auto ib_res = rhi.CreateBuffer({.size = cube_indices.size(),
                                  .usage = mosaic::rhi::BufferUsage::Index,
                                  .memory = mosaic::rhi::MemoryAccess::Upload});
  if (!ib_res) {
    std::fprintf(stderr, "CreateBuffer(Index) failed: %s\n", ib_res.error().message.c_str());
    return 1;
  }
  ctx.ib = *ib_res;

  {
    auto m_vb = rhi.MapBuffer(ctx.vb);
    if (!m_vb) {
      std::fprintf(stderr, "MapBuffer(Vertex) failed: %s\n", m_vb.error().message.c_str());
      return 1;
    }
    std::memcpy(m_vb->data(), cube_vertices.data(), cube_vertices.size());
    (void)rhi.FlushMappedBuffer(ctx.vb);

    auto m_ib = rhi.MapBuffer(ctx.ib);
    if (!m_ib) {
      std::fprintf(stderr, "MapBuffer(Index) failed: %s\n", m_ib.error().message.c_str());
      return 1;
    }
    std::memcpy(m_ib->data(), cube_indices.data(), cube_indices.size());
    (void)rhi.FlushMappedBuffer(ctx.ib);
  }

  auto make_depth = [&](u32 w, u32 h) -> mosaic::Result<mosaic::rhi::TextureHandle> {
    return rhi.CreateTexture({.format = mosaic::rhi::Format::D32_FLOAT,
                              .width = w,
                              .height = h,
                              .usage = mosaic::rhi::TextureUsage::DepthStencilAttachment});
  };
  auto depth_res = make_depth(sw_w, sw_h);
  if (!depth_res) {
    std::fprintf(stderr, "CreateTexture(Depth) failed: %s\n", depth_res.error().message.c_str());
    return 1;
  }
  ctx.depth_tex = *depth_res;

  /* Pipeline is created lazily on frame 0 using the actual swapchain image format */
  mosaic::rhi::Format pipeline_format = mosaic::rhi::Format::UNKNOWN;

  /* ECS World + Mosaic fixed-timestep Schedule */
  mosaic::ecs::World world;
  u32 rng_seed = 0xC0FFEEu;
  SpawnScene(world, rng_seed);

  const auto bounce = [&world](mosaic::App &a) -> mosaic::VoidResult {
    const f32 dt = static_cast<f32>(a.LastDeltaSeconds());
    for (auto [e, tr, body] : world.View<mosaic::ecs::TransformComponent, BodyVisual>()) {
      (void)e;
      if (body.is_floor)
        continue;
      body.velocity.y -= 9.81f * dt;
      tr.position += body.velocity * dt;
      const f32 min_y = tr.scale.y * 0.5f;
      if (tr.position.y < min_y) {
        tr.position.y = min_y;
        body.velocity.y = std::abs(body.velocity.y) * 0.82f;
        if (body.velocity.y < 1.8f)
          body.velocity.y = 4.2f;
      }
      if (std::abs(tr.position.x) > 8.0f)
        body.velocity.x = -body.velocity.x;
      if (std::abs(tr.position.z) > 8.0f)
        body.velocity.z = -body.velocity.z;
      const glm::quat dq = glm::angleAxis(glm::length(body.spin) * dt, glm::normalize(body.spin));
      tr.rotation = glm::normalize(dq * tr.rotation);
    }
    mosaic::world::UpdateTransforms(world, a.StepCount(), true);
    return {};
  };
  mosaic::Schedule &schedule = app.MainSchedule();
  if (auto r = schedule.AddStage("sim")
                   .and_then([&] { return schedule.AddSystem("sim", "bounce_physics", bounce); })
                   .and_then([&] { return schedule.Compile(); });
      !r) {
    std::fprintf(stderr, "Schedule setup failed: %s\n", r.error().message.c_str());
    return 1;
  }

  f32 cam_yaw = 0.6f, cam_dist = 14.0f, cam_height = 5.5f;
  u64 frame_idx = 0;
  u64 fps_frames = 0;
  auto prev_time = std::chrono::steady_clock::now();
  auto fps_time = prev_time;

  bool stepped = true;
  /* Frame n of a screenshot run must not depend on who is typing. */
  mosaic::input::SetCaptureKeyboard(screenshot.Requested());

  while (mosaic::window::IsAlive(ctx.win)) {
    mosaic::input::Update();
    mosaic::window::PollEvents();
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::Escape))
      break;

    const auto now = std::chrono::steady_clock::now();
    const f32 dt = screenshot.Requested()
                       ? static_cast<f32>(host_cfg.fixed_dt)
                       : std::min(std::chrono::duration<f32>(now - prev_time).count(), 0.05f);
    prev_time = now;

    /* Interactive controls */
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::A) ||
        mosaic::input::IsKeyDown(mosaic::input::Keys::Left))
      cam_yaw -= 1.6f * dt;
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::D) ||
        mosaic::input::IsKeyDown(mosaic::input::Keys::Right))
      cam_yaw += 1.6f * dt;
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::W) ||
        mosaic::input::IsKeyDown(mosaic::input::Keys::Up))
      cam_dist = std::max(4.0f, cam_dist - 8.0f * dt);
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::S) ||
        mosaic::input::IsKeyDown(mosaic::input::Keys::Down))
      cam_dist = std::min(30.0f, cam_dist + 8.0f * dt);
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::E))
      cam_height += 6.0f * dt;
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::Q))
      cam_height = std::max(1.0f, cam_height - 6.0f * dt);
    if (mosaic::input::IsKeyPressed(mosaic::input::Keys::Space))
      SpawnOneCube(world, rng_seed, {0.0f, 5.0f, 0.0f});
    if (mosaic::input::IsKeyPressed(mosaic::input::Keys::R)) {
      world = mosaic::ecs::World{};
      SpawnScene(world, rng_seed);
    }

    const u32 cur_w = mosaic::window::GetWidth(ctx.win);
    const u32 cur_h = mosaic::window::GetHeight(ctx.win);
    if (cur_w == 0 || cur_h == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      continue;
    }
    if (cur_w != sw_w || cur_h != sw_h) {
      sw_w = cur_w;
      sw_h = cur_h;
      if (auto r =
              rhi.ResizeSwapchain(ctx.swapchain, {.width = sw_w, .height = sw_h, .vsync = true});
          !r) {
        std::fprintf(stderr, "ResizeSwapchain failed: %s\n", r.error().message.c_str());
        continue;
      }
      auto resized_depth = make_depth(sw_w, sw_h);
      if (!resized_depth) {
        std::fprintf(stderr, "CreateTexture(Depth) on resize failed: %s\n",
                     resized_depth.error().message.c_str());
        break;
      }
      (void)rhi.Destroy(ctx.depth_tex);
      ctx.depth_tex = *resized_depth;
    }

    if (auto r = app.StepFixed(static_cast<f64>(dt)); !r) {
      std::fprintf(stderr, "StepFixed failed: %s\n", r.error().message.c_str());
      stepped = false;
      break;
    }

    auto acq_res = mosaic::rhi::AcquiredImage::Acquire(rhi, ctx.swapchain);
    if (!acq_res) {
      std::fprintf(stderr, "Acquire failed: %s\n", acq_res.error().message.c_str());
      continue;
    }
    auto acq = std::move(*acq_res);
    if (acq.Status() == mosaic::rhi::SwapchainStatus::Timeout ||
        acq.Status() == mosaic::rhi::SwapchainStatus::ZeroExtent)
      continue;
    if (acq.Status() == mosaic::rhi::SwapchainStatus::OutOfDate) {
      if (auto r =
              rhi.ResizeSwapchain(ctx.swapchain, {.width = sw_w, .height = sw_h, .vsync = true});
          !r) {
        std::fprintf(stderr, "ResizeSwapchain failed: %s\n", r.error().message.c_str());
        continue;
      }
      auto resized_depth = make_depth(sw_w, sw_h);
      if (!resized_depth) {
        std::fprintf(stderr, "CreateTexture(Depth) on out-of-date failed: %s\n",
                     resized_depth.error().message.c_str());
        break;
      }
      (void)rhi.Destroy(ctx.depth_tex);
      ctx.depth_tex = *resized_depth;
      continue;
    }

    if (!ctx.pipeline || pipeline_format != acq->format) {
      auto p_res = mosaic::gfx::ShaderPipeline::CreateMaterial(
          rhi, assets,
          {.vertex_shader = "shaders/sandbox.vertex",
           .fragment_shader = "shaders/sandbox.fragment",
           .color_formats = {acq->format},
           .block_sizes = {.push_constants = sizeof(PushData)}});
      if (!p_res) {
        std::fprintf(stderr, "ShaderPipeline::CreateMaterial failed: %s\n",
                     p_res.error().message.c_str());
        break;
      }
      ctx.pipeline = std::move(*p_res);
      ctx.pipeline.AttachHotReload(reloader, rhi);
      pipeline_format = acq->format;
    }
    if (!screenshot.Requested()) {
      (void)reloader.PollAndReload(rhi, dt);
    }

    const bool do_cap = renderdoc.IsAttached() && app.CaptureFrame() == frame_idx;
    const mosaic::rhi::ScopedFrameCapture capture(do_cap ? &renderdoc : nullptr);

    auto enc_res = rhi.BeginCommands(mosaic::rhi::QueueType::Graphics);
    if (!enc_res) {
      std::fprintf(stderr, "BeginCommands failed: %s\n", enc_res.error().message.c_str());
      break;
    }
    auto enc = std::move(*enc_res);

    const mosaic::rhi::TextureBarrier to_rt{
        .texture = acq.Image(),
        .before = {mosaic::rhi::PipelineStage::ColorOutput, mosaic::rhi::AccessFlags::None},
        .after = {mosaic::rhi::PipelineStage::ColorOutput, mosaic::rhi::AccessFlags::ColorWrite},
        .old_layout = mosaic::rhi::ImageLayout::Undefined,
        .new_layout = mosaic::rhi::ImageLayout::ColorAttachment,
    };
    const mosaic::rhi::TextureBarrier to_depth{
        .texture = ctx.depth_tex,
        .before = {mosaic::rhi::PipelineStage::DepthStencil, mosaic::rhi::AccessFlags::None},
        .after = {mosaic::rhi::PipelineStage::DepthStencil,
                  mosaic::rhi::AccessFlags::DepthStencilWrite},
        .old_layout = mosaic::rhi::ImageLayout::Undefined,
        .new_layout = mosaic::rhi::ImageLayout::DepthStencilAttachment,
        .range = {.aspects = mosaic::rhi::ImageAspect::Depth},
    };
    const std::array<mosaic::rhi::TextureBarrier, 2> begin_barriers = {to_rt, to_depth};
    (void)enc.Barrier({.textures = begin_barriers});

    const mosaic::rhi::RenderingAttachment color_att{
        .texture = acq.Image(),
        .layout = mosaic::rhi::ImageLayout::ColorAttachment,
        .load = mosaic::rhi::LoadOp::CLEAR,
        .store = mosaic::rhi::StoreOp::STORE,
        .clear_color = {0.06f, 0.08f, 0.13f, 1.0f},
    };
    const mosaic::rhi::RenderingAttachment depth_att{
        .texture = ctx.depth_tex,
        .layout = mosaic::rhi::ImageLayout::DepthStencilAttachment,
        .load = mosaic::rhi::LoadOp::CLEAR,
        .store = mosaic::rhi::StoreOp::STORE,
        .clear_depth = 0.0f, /* Reversed-Z far plane */
    };
    const std::array<mosaic::rhi::RenderingAttachment, 1> colors = {color_att};
    if (auto r = enc.BeginRendering(
            {.width = sw_w, .height = sw_h, .colors = colors, .depth_stencil = &depth_att});
        !r) {
      std::fprintf(stderr, "BeginRendering failed: %s\n", r.error().message.c_str());
      break;
    }
    (void)enc.SetViewport({0.0f, 0.0f, static_cast<f32>(sw_w), static_cast<f32>(sw_h), 0.0f, 1.0f});
    (void)enc.SetScissor({0, 0, sw_w, sw_h});
    (void)enc.BindPipeline(ctx.pipeline.Handle());
    (void)enc.BindVertexBuffer(0, ctx.vb);
    (void)enc.BindIndexBuffer(ctx.ib, mosaic::rhi::IndexFormat::UINT32);

    const glm::vec3 cam_pos{std::cos(cam_yaw) * cam_dist, cam_height, std::sin(cam_yaw) * cam_dist};
    const glm::mat4 view =
        glm::lookAt(cam_pos, glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 proj = mosaic::gfx_3d::ReverseZPerspective(
        glm::radians(55.0f), static_cast<f32>(sw_w) / static_cast<f32>(sw_h), 0.1f, 150.0f);
    const glm::mat4 vp = proj * view;
    const glm::vec3 sun = glm::normalize(glm::vec3(0.6f, 1.0f, 0.45f));

    u32 draw_calls = 0;
    for (auto [e, wt, body] :
         world.View<const mosaic::ecs::WorldTransformComponent, const BodyVisual>()) {
      (void)e;
      const glm::mat3 inv_rot = glm::transpose(glm::mat3(wt.world));
      const glm::vec3 pos = glm::vec3(wt.world[3]);
      PushData pc{};
      pc.mvp = vp * wt.world;
      pc.light_dir_local = glm::vec4(glm::normalize(inv_rot * sun), 0.0f);
      pc.base_color = body.color;
      pc.view_dir_local = glm::vec4(glm::normalize(inv_rot * glm::normalize(cam_pos - pos)), 0.0f);
      (void)enc.PushConstants(0, std::as_bytes(std::span<const PushData, 1>(&pc, 1)));
      (void)enc.DrawIndexed(static_cast<u32>(cube.indices.size()));
      ++draw_calls;
    }

    (void)enc.EndRendering();

    if (auto r = screenshot.Record(rhi, enc, acq.Image(), mosaic::rhi::ImageLayout::ColorAttachment,
                                   acq->format, sw_w, sw_h, frame_idx);
        !r) {
      std::fprintf(stderr, "Screenshot failed: %s\n", r.error().message.c_str());
      break;
    }

    const mosaic::rhi::TextureBarrier to_present{
        .texture = acq.Image(),
        .before = {mosaic::rhi::PipelineStage::ColorOutput, mosaic::rhi::AccessFlags::ColorWrite},
        .after = {mosaic::rhi::PipelineStage::None, mosaic::rhi::AccessFlags::None},
        .old_layout = mosaic::rhi::ImageLayout::ColorAttachment,
        .new_layout = mosaic::rhi::ImageLayout::Present,
    };
    const std::array<mosaic::rhi::TextureBarrier, 1> end_barriers = {to_present};
    (void)enc.Barrier({.textures = end_barriers});

    auto pt_res = rhi.Submit(std::move(enc), {.acquisition = &acq.Get()});
    if (!pt_res) {
      std::fprintf(stderr, "Submit failed: %s\n", pt_res.error().message.c_str());
      break;
    }
    if (auto pr = acq.Present(); !pr) {
      std::fprintf(stderr, "Present failed: %s\n", pr.error().message.c_str());
      break;
    }
    screenshot.Submitted(*pt_res);
    (void)rhi.Wait(*pt_res);
    if (auto r = screenshot.Poll(); !r) {
      std::fprintf(stderr, "Screenshot failed: %s\n", r.error().message.c_str());
      break;
    }
    (void)rhi.CollectGarbage();

    ++frame_idx;
    ++fps_frames;
    const f32 fps_elapsed = std::chrono::duration<f32>(now - fps_time).count();
    if (fps_elapsed >= 0.5f) {
      char title[192];
      std::snprintf(title, sizeof(title),
                    "Mosaic Vulkan 1.4 Sandbox | %.0f FPS | %u Cubes | WASD/QE: Camera | Space: "
                    "Spawn | R: Reset",
                    static_cast<f64>(fps_frames) / fps_elapsed, draw_calls);
      mosaic::window::SetTitle(ctx.win, title);
      fps_frames = 0;
      fps_time = now;
    }
    if (host_cfg.max_frames > 0u && frame_idx >= host_cfg.max_frames)
      break;
  }

  const auto shot = screenshot.Finish();
  if (!shot) {
    std::fprintf(stderr, "Screenshot failed: %s\n", shot.error().message.c_str());
  }
  ctx.Shutdown();
  return shot && stepped ? 0 : 1;
}