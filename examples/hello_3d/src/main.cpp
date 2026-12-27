/* Minimal compile-tested 3D onboarding example for Mosaic.
   Demonstrates the real production stack: RuntimeHost, Assets, EcsRuntime,
   RhiDevice, RenderContext, FrameBuilder, GpuScene, EcsRenderSync,
   Forward3DPipeline, and reverse-order teardown. */

#include <algorithm>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/platform/input.hpp>
#if defined(HELLO_3D_SHADER_HOT_RELOAD)
#include <filesystem>

#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/platform/process.hpp>
#endif
#include <mosaic/rhi/rhi_device.hpp>
#include <mosaic/ecs/transforms.hpp>

namespace {

struct Hello3DState {
  const char *argv0 = nullptr;
  mosaic::Assets assets{};
  mosaic::ecs::EcsRuntime ecs{};
  std::unique_ptr<mosaic::rhi::RhiDevice> rhi{};
  mosaic::gfx::RenderContext render_ctx{};
  mosaic::gfx_3d::GpuScene gpu_scene{};
  mosaic::gfx_3d::Forward3DPipeline pipeline{};
  mosaic::gfx::ScreenshotOption screenshot{};
  std::vector<mosaic::gfx_3d::GpuLight> lights{};
  mosaic::ecs::Entity cube = mosaic::ecs::InvalidEntity;
  f32 spin_angle = 0.0f;
#if defined(HELLO_3D_SHADER_HOT_RELOAD)
  mosaic::gfx::ShaderHotReloader reloader{};
  std::vector<mosaic::gfx::ShaderSubscription> shader_subscriptions{};
  bool shaders_changed = false;

  /* Editing forward_pbr, sky_dome or ui_quad .slang (or a file they include) takes effect in the
     running window. A shader that does not compile is reported and the old one stays. */
  void WatchShaders() {
    using Stage = mosaic::rhi::ShaderStage;
    const std::filesystem::path exe{mosaic::platform::GetExecutablePath()};
    const std::string built = (exe.parent_path() / "content/engine/assets/shaders").string();
    mosaic::gfx::ShaderRecompileConfig recompile{
        .source_dir = HELLO_3D_SHADER_SOURCES,
        .output_dir = built,
        .cook = HELLO_3D_COOK,
        .slangc = HELLO_3D_SLANGC,
        .include_dirs = {HELLO_3D_SHADER_SOURCES},
        .rules = {
            {"forward_pbr.slang", "forward_pbr", Stage::Vertex, "vertexMain"},
            {"forward_pbr.slang", "forward_pbr", Stage::Fragment, "fragmentMain"},
            {"forward_pbr.slang", "forward_pbr_opaque", Stage::Fragment, "fragmentMainOpaque"},
            {"sky_dome.slang", "sky_dome", Stage::Vertex, "vertexMain"},
            {"sky_dome.slang", "sky_dome", Stage::Fragment, "fragmentMain"},
            {"ui_quad.slang", "ui_quad", Stage::Vertex, "vertexMain"},
            {"ui_quad.slang", "ui_quad", Stage::Fragment, "fragmentMain"}}};
    for (const auto &rule : recompile.rules) {
      const char *stage = rule.stage == Stage::Vertex ? ".vertex.spv" : ".fragment.spv";
      shader_subscriptions.push_back(reloader.Subscribe(
          rule.name + stage, rule.stage, [this](const mosaic::gfx::ShaderReloadEvent &event) {
            (void)rhi->Destroy(event.new_shader); /* the pipeline loads its own */
            shaders_changed = true;
            return true;
          }));
    }
    auto watching = reloader.WatchDirectory(built);
    if (watching) {
      watching = reloader.WatchSources(std::move(recompile));
    }
    if (!watching) {
      std::fprintf(stderr, "Shader hot reload is off: %s\n", watching.error().message.c_str());
    }
  }
#endif

  /* Only the sky and the HUD on top of forward PBR, tone mapped in the shader. */
  mosaic::VoidResult CreatePipeline() {
    MOSAIC_TRY_ASSIGN(pipeline,
                      mosaic::gfx_3d::Forward3DPipeline::Create(*rhi, assets,
                                                                {.shadows = false,
                                                                 .clustered_lights = false,
                                                                 .gpu_culling = false,
                                                                 .ssao = false,
                                                                 .hdr_post = false,
                                                                 .debug_draw = false}));
    return {};
  }

  mosaic::VoidResult OnInit(mosaic::RuntimeHost &host) {
    MOSAIC_TRY(assets.MountEngineDefaults(argv0 != nullptr ? argv0 : ""));

    const mosaic::rhi::DeviceDesc dev_desc{
        .presentation_window = host.GetWindow(),
        .validation = false,
        .app_name = host.Config().title,
    };
    auto dev_res = mosaic::rhi::RhiDevice::Create(dev_desc);
    if (!dev_res) {
      return std::unexpected(dev_res.error());
    }
    rhi = std::move(*dev_res);

    const mosaic::gfx::RenderContextConfig ctx_cfg{
        .width = host.FrameState().window_width,
        .height = host.FrameState().window_height,
        .vsync = true,
        .enable_gpu_profiler = false,
        .create_swapchain = true,
    };
    MOSAIC_TRY(render_ctx.Initialize(*rhi, ctx_cfg));
    MOSAIC_TRY(CreatePipeline());
#if defined(HELLO_3D_SHADER_HOT_RELOAD)
    WatchShaders();
#endif

    /* Upload unit box and ground plane meshes plus two PBR materials. */
    auto box_res = gpu_scene.UploadMesh(*rhi, mosaic::assets::MakeBoxMesh(1.0f, 1.0f, 1.0f));
    if (!box_res) {
      return std::unexpected(box_res.error());
    }
    auto floor_res =
        gpu_scene.UploadMesh(*rhi, mosaic::assets::MakePlaneMesh(16.0f, 16.0f, 1u, 1u));
    if (!floor_res) {
      return std::unexpected(floor_res.error());
    }
    auto cube_mat_res = gpu_scene.CreateMaterial({
        .base_color = {0.22f, 0.68f, 0.96f, 1.0f},
        .metallic = 0.15f,
        .roughness = 0.35f,
    });
    if (!cube_mat_res) {
      return std::unexpected(cube_mat_res.error());
    }
    auto floor_mat_res = gpu_scene.CreateMaterial({
        .base_color = {0.32f, 0.36f, 0.42f, 1.0f},
        .metallic = 0.0f,
        .roughness = 0.80f,
    });
    if (!floor_mat_res) {
      return std::unexpected(floor_mat_res.error());
    }

    auto &world = ecs.GetWorld();

    /* Primary Reverse-Z camera (EcsRenderSync builds view/proj automatically). */
    const auto cam = world.Create();
    auto &cc = world.Add<mosaic::ecs::CameraComponent>(cam);
    cc.position = {0.0f, 2.2f, 5.5f};
    cc.pitch = glm::radians(-16.0f);
    cc.near_plane = 0.1f;
    cc.far_plane = 200.0f;

    /* Ground plane entity. */
    const auto floor_e = world.Create();
    auto &floor_tr = mosaic::ecs::AddTransform(world, floor_e);
    floor_tr.position = {0.0f, 0.0f, 0.0f};
    world.Add<mosaic::ecs::RenderMeshRefComponent>(
        floor_e,
        mosaic::ecs::RenderMeshRefComponent{.mesh = *floor_res, .material = *floor_mat_res});

    /* Rotating hero cube entity. */
    cube = world.Create();
    auto &cube_tr = mosaic::ecs::AddTransform(world, cube);
    cube_tr.position = {0.0f, 1.0f, 0.0f};
    world.Add<mosaic::ecs::RenderMeshRefComponent>(
        cube, mosaic::ecs::RenderMeshRefComponent{.mesh = *box_res, .material = *cube_mat_res});

    /* Directional sun light entity. */
    const auto sun = world.Create();
    auto &sun_tr = mosaic::ecs::AddTransform(world, sun);
    sun_tr.rotation = glm::quat(glm::vec3(glm::radians(-48.0f), glm::radians(38.0f), 0.0f));
    world.Add<mosaic::ecs::LightComponent>(
        sun, mosaic::ecs::LightComponent{.type = mosaic::rhi::LightType::DIRECTIONAL,
                                         .color = {1.0f, 0.96f, 0.88f},
                                         .intensity = 3.2f});

    mosaic::world::UpdateTransforms(world, 0u, true);
    return {};
  }

  void OnUpdate(mosaic::RuntimeHost &host, const mosaic::RuntimeFrameState &frame) {
    if (mosaic::input::IsKeyPressed(mosaic::input::Keys::Escape)) {
      host.RequestExit(0);
      return;
    }

    const f32 dt = static_cast<f32>(frame.frame_dt);
#if defined(HELLO_3D_SHADER_HOT_RELOAD)
    (void)reloader.PollAndReload(*rhi, dt);
    if (std::exchange(shaders_changed, false)) {
      /* Outside a frame; on failure the previous pipeline stays. */
      if (auto built = CreatePipeline(); !built) {
        std::fprintf(stderr, "Shader reload failed: %s\n", built.error().message.c_str());
      }
    }
#endif
    spin_angle += dt * 0.9f;

    auto &cube_tr = ecs.GetWorld().Get<mosaic::ecs::TransformComponent>(cube);
    constexpr f32 kMoveSpeed = 3.0f;
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::A)) {
      cube_tr.position.x -= kMoveSpeed * dt;
    }
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::D)) {
      cube_tr.position.x += kMoveSpeed * dt;
    }
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::W)) {
      cube_tr.position.z -= kMoveSpeed * dt;
    }
    if (mosaic::input::IsKeyDown(mosaic::input::Keys::S)) {
      cube_tr.position.z += kMoveSpeed * dt;
    }
    cube_tr.rotation = glm::angleAxis(spin_angle, glm::normalize(glm::vec3(0.35f, 1.0f, 0.15f)));
    cube_tr.dirty = true;

    mosaic::world::UpdateTransforms(ecs.GetWorld(), frame.frame_index, true);
  }

  void OnResize(mosaic::RuntimeHost &, u32 width, u32 height) {
    if (rhi && render_ctx.IsReady() && width > 0u && height > 0u) {
      (void)render_ctx.Resize(*rhi, width, height);
    }
  }

  void OnRender(mosaic::RuntimeHost &host, const mosaic::RuntimeFrameState &frame) {
    if (!rhi || !render_ctx.IsReady()) {
      return;
    }

    auto frame_res = render_ctx.BeginFrame(*rhi);
    if (!frame_res) {
      std::fprintf(stderr, "RenderContext::BeginFrame failed: %s\n",
                   frame_res.error().message.c_str());
      host.RequestExit(1);
      return;
    }

    auto &fg = *frame_res;
    if (!fg.IsSkipped()) {
      const f32 aspect = static_cast<f32>(fg.Width()) / static_cast<f32>(std::max(fg.Height(), 1u));
      mosaic::gfx_3d::EcsFrameInputs inputs{};
      mosaic::gfx_3d::EcsRenderSync::SyncFrame(ecs.GetWorld(), gpu_scene, lights, aspect, inputs);

      mosaic::gfx::HudRenderer &hud = pipeline.Hud();
      hud.Clear();
      hud.DrawRect(14.0f, 14.0f, 310.0f, 44.0f, {0.05f, 0.08f, 0.12f, 0.78f});
      hud.DrawText(24.0f, 22.0f, 1.5f, "MOSAIC HELLO 3D", {0.95f, 0.98f, 1.0f, 1.0f});
      hud.DrawText(24.0f, 40.0f, 1.0f, "WASD: move cube | ESC: exit", {0.72f, 0.84f, 0.96f, 1.0f});

      const mosaic::gfx_3d::Forward3DFrameInput input{
          .scene = &gpu_scene,
          .camera = inputs.camera,
          .sun = inputs.sun,
          .clear_color = {0.09f, 0.13f, 0.20f, 1.0f},
      };
      if (auto r = pipeline.AddToGraph(fg, input); !r) {
        std::fprintf(stderr, "Forward3DPipeline::AddToGraph failed: %s\n",
                     r.error().message.c_str());
        host.RequestExit(1);
        return;
      }
      screenshot.AddToGraph(*rhi, fg, fg.ImportSwapchain(), frame.frame_index);

      if (auto er = render_ctx.EndFrame(*rhi, fg); !er) {
        std::fprintf(stderr, "RenderContext::EndFrame failed: %s\n", er.error().message.c_str());
        host.RequestExit(1);
        return;
      }
    }
  }

  void OnShutdown(mosaic::RuntimeHost &host) {
    if (!rhi) {
      return;
    }
    /* Strict reverse-order teardown: wait idle, collect garbage, destroy the
       pipeline, scene, render context, and finally reset the RHI device. */
    render_ctx.WaitIdle(*rhi);
    (void)rhi->CollectGarbage();
    if (auto shot = screenshot.Finish(); !shot) {
      std::fprintf(stderr, "Screenshot failed: %s\n", shot.error().message.c_str());
      host.RequestExit(1);
    }
    pipeline.Destroy();
    gpu_scene.DestroyAll(*rhi);
    render_ctx.Destroy(*rhi);
    rhi.reset();
  }
};

} /* namespace */

int main(int argc, char **argv) {
  mosaic::RuntimeHostConfig cfg{};
  cfg.title = "Mosaic - Hello 3D";
  cfg.width = 1280u;
  cfg.height = 720u;
  cfg.resizable = true;

  Hello3DState state{};
  state.argv0 = (argc > 0) ? argv[0] : nullptr;
  if (auto r = state.screenshot.ParseArgs(argc, argv); !r) {
    std::fprintf(stderr, "%s\n", r.error().message.c_str());
    return 1;
  }
  cfg.fixed_frame_time = state.screenshot.Requested();

  mosaic::RuntimeHostCallbacks callbacks{};
  callbacks.on_init = [&state](mosaic::RuntimeHost &host) { return state.OnInit(host); };
  callbacks.on_update = [&state](mosaic::RuntimeHost &host,
                                 const mosaic::RuntimeFrameState &frame) {
    state.OnUpdate(host, frame);
  };
  callbacks.on_resize = [&state](mosaic::RuntimeHost &host, u32 w, u32 h) {
    state.OnResize(host, w, h);
  };
  callbacks.on_render = [&state](mosaic::RuntimeHost &host,
                                 const mosaic::RuntimeFrameState &frame) {
    state.OnRender(host, frame);
  };
  callbacks.on_shutdown = [&state](mosaic::RuntimeHost &host) { state.OnShutdown(host); };

  mosaic::RuntimeHost host;
  if (auto res = host.Run(cfg, std::move(callbacks), argc, argv); !res) {
    std::fprintf(stderr, "RuntimeHost::Run failed: %s\n", res.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}
