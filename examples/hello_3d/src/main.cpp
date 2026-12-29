/* Minimal compile-tested 3D onboarding example for Mosaic.
   Demonstrates the real production stack: RuntimeHost, Assets, EcsRuntime,
   RhiDevice, RenderContext, FrameBuilder, GpuScene, EcsRenderSync,
   Forward3DPipeline, and reverse-order teardown. */

#include <cstdio>
#include <memory>
#include <string>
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

  /* Saving a .slang file takes effect in the running window. A shader that does not compile is
     reported and the old one stays. */
  mosaic::VoidResult WatchShaders() {
    const std::string exe = mosaic::platform::GetExecutablePath();
    const std::string built =
        exe.substr(0u, exe.find_last_of("/\\") + 1u) + "content/engine/assets/shaders";
    MOSAIC_TRY(reloader.WatchDirectory(built));
    MOSAIC_TRY(reloader.WatchSources({.source_dir = HELLO_3D_SHADER_SOURCES,
                                      .output_dir = built,
                                      .cook = HELLO_3D_COOK,
                                      .slangc = HELLO_3D_SLANGC,
                                      .include_dirs = {HELLO_3D_SHADER_SOURCES}}));
    pipeline.AttachHotReload(reloader);
    return {};
  }
#endif

  mosaic::VoidResult OnInit(mosaic::RuntimeHost &host) {
    MOSAIC_TRY(assets.MountEngineDefaults(argv0 != nullptr ? argv0 : ""));

    const mosaic::rhi::DeviceDesc dev_desc{
        .presentation_window = host.GetWindow(),
        .validation = false,
        .app_name = host.Config().title,
    };
    MOSAIC_TRY_ASSIGN(rhi, mosaic::rhi::RhiDevice::Create(dev_desc));

    const mosaic::gfx::RenderContextConfig ctx_cfg{
        .width = host.FrameState().window_width,
        .height = host.FrameState().window_height,
        .vsync = true,
        .enable_gpu_profiler = false,
        .create_swapchain = true,
        .frame_graph = {.dump_graphs = host.GetApp().DumpGraphs()},
    };
    MOSAIC_TRY(render_ctx.Initialize(*rhi, ctx_cfg));

    /* Only the sky and the HUD on top of forward PBR, tone mapped in the shader. */
    MOSAIC_TRY_ASSIGN(pipeline,
                      mosaic::gfx_3d::Forward3DPipeline::Create(*rhi, assets,
                                                                {.shadows = false,
                                                                 .clustered_lights = false,
                                                                 .gpu_culling = false,
                                                                 .ssao = false,
                                                                 .hdr_post = false,
                                                                 .debug_draw = false}));
#if defined(HELLO_3D_SHADER_HOT_RELOAD)
    if (auto watching = WatchShaders(); !watching) {
      std::fprintf(stderr, "Shader hot reload is off: %s\n", watching.error().message.c_str());
    }
#endif

    /* Upload unit box and ground plane meshes plus two PBR materials. */
    MOSAIC_TRY_ASSIGN(const auto box_mesh,
                      gpu_scene.UploadMesh(*rhi, mosaic::assets::MakeBoxMesh(1.0f, 1.0f, 1.0f)));
    MOSAIC_TRY_ASSIGN(
        const auto floor_mesh,
        gpu_scene.UploadMesh(*rhi, mosaic::assets::MakePlaneMesh(16.0f, 16.0f, 1u, 1u)));
    MOSAIC_TRY_ASSIGN(const auto cube_material, gpu_scene.CreateMaterial({
                                                    .base_color = {0.22f, 0.68f, 0.96f, 1.0f},
                                                    .metallic = 0.15f,
                                                    .roughness = 0.35f,
                                                }));
    MOSAIC_TRY_ASSIGN(const auto floor_material, gpu_scene.CreateMaterial({
                                                     .base_color = {0.32f, 0.36f, 0.42f, 1.0f},
                                                     .metallic = 0.0f,
                                                     .roughness = 0.80f,
                                                 }));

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
        mosaic::ecs::RenderMeshRefComponent{.mesh = floor_mesh, .material = floor_material});

    /* Rotating hero cube entity. */
    cube = world.Create();
    auto &cube_tr = mosaic::ecs::AddTransform(world, cube);
    cube_tr.position = {0.0f, 1.0f, 0.0f};
    world.Add<mosaic::ecs::RenderMeshRefComponent>(
        cube, mosaic::ecs::RenderMeshRefComponent{.mesh = box_mesh, .material = cube_material});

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
    /* Between frames; on failure the previous passes stay. */
    if (auto reloaded = pipeline.ReloadChangedShaders(assets); !reloaded) {
      std::fprintf(stderr, "Shader reload failed: %s\n", reloaded.error().message.c_str());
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

  mosaic::VoidResult OnResize(mosaic::RuntimeHost &, u32 width, u32 height) {
    return render_ctx.Resize(*rhi, width, height);
  }

  mosaic::VoidResult OnRender(mosaic::RuntimeHost &, const mosaic::RuntimeFrameState &frame) {
    return render_ctx.RenderFrame(*rhi, [&](mosaic::gfx::FrameBuilder &fg) -> mosaic::VoidResult {
      const f32 aspect = static_cast<f32>(fg.Width()) / static_cast<f32>(fg.Height());
      mosaic::gfx_3d::EcsFrameInputs inputs{};
      mosaic::gfx_3d::EcsRenderSync::SyncFrame(ecs.GetWorld(), gpu_scene, lights, aspect, inputs);

      mosaic::gfx::HudRenderer &hud = pipeline.Hud();
      hud.Clear();
      hud.DrawRect(14.0f, 14.0f, 310.0f, 44.0f, {0.05f, 0.08f, 0.12f, 0.78f});
      hud.DrawText(24.0f, 22.0f, 1.5f, "MOSAIC HELLO 3D", {0.95f, 0.98f, 1.0f, 1.0f});
      hud.DrawText(24.0f, 40.0f, 1.0f, "WASD: move cube | ESC: exit", {0.72f, 0.84f, 0.96f, 1.0f});

      MOSAIC_TRY(pipeline.AddToGraph(fg, {
                                             .scene = &gpu_scene,
                                             .camera = inputs.camera,
                                             .sun = inputs.sun,
                                             .clear_color = {0.09f, 0.13f, 0.20f, 1.0f},
                                         }));
      screenshot.AddToGraph(*rhi, fg, fg.ImportSwapchain(), frame.frame_index);
      return {};
    });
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

  mosaic::RuntimeHost host;
  if (auto run = host.Run(cfg, mosaic::BindCallbacks(state), argc, argv); !run) {
    std::fprintf(stderr, "%s\n", run.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}
