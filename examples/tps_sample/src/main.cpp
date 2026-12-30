/* Playable Third-Person Architectural Showcase Sample ("Mosaic Foundry & Sky Courtyard").
   Full-Showcase Edition running on mosaic::RuntimeHost + mosaic::gfx::RenderContext +
   FrameGraph + GpuScene + composable opt-in passes with:
   - Mixamo FBX/glTF skeletal character & locomotion clip loading via Assimp +
     Mosaic AnimGraph + LocomotionSystem + LookAt IK + Montage Notifies +
     foot placement on stairs and ramps + ragdoll (X) +
     GPU compute skinning as an explicit FrameGraph pass.
   - Full Rendering Showcase (all opt-in from game code, zero engine hardcoding):
     * Hardware Tessellation + Heightmap Displacement (V / F11) on subdivided
       96m architectural paver plaza with dedicated procedural stone heightmap.
     * Steep Parallax Occlusion Mapping + Self-Shadowing (M / F12) with dedicated
       coffered panel & brushed-metal heightmaps on columns, walls, and bunkers.
     * Volumetric Directional God Rays (G / F10) streaming through the West
       Cathedral's 13 clerestory louver beams and South Arrival Arch.
     * Selectable Anti-Aliasing (F9 / T): MSAA 4x, TAA, FXAA 3.11, or OFF +
       live-tunable AMD FidelityFX CAS Contrast-Adaptive Sharpness ([ / ]).
     * 4 Art-Directed Live Lighting Presets (F8 / L) with pre-baked zero-stall
       Procedural Sky IBL cubemaps, Live Sun Orbit (F7 / O), 2048px 4-Cascade
       CSM, Clustered Forward+ (69-109 lights), Reverse-Z Depth/Velocity + Hi-Z
       GPU Culling, SSAO, HDR Bloom + ACES Tone-Mapping, 3D Spatial Audio,
       DebugDraw, and full live GPU-profiler Showcase HUD. */

#include <thread>

#include "tps_state.hpp"

int main(int argc, char **argv) {
  tps_sample::TpsSampleState state{};
  state.argv0 = (argc > 0) ? argv[0] : nullptr;

  mosaic::RuntimeHostConfig host_cfg{};
  host_cfg.app_config.worker_threads = std::clamp(std::thread::hardware_concurrency() / 2u, 2u, 4u);
  host_cfg.title = "Mosaic Foundry & Sky Courtyard | Full Rendering Showcase";
  host_cfg.width = 1280u;
  host_cfg.height = 800u;
  host_cfg.resizable = true;
  host_cfg.fixed_dt = 1.0 / 60.0;
  host_cfg.max_frame_dt = 0.05;
  host_cfg.target_fps = 120.0;
  host_cfg.parse_cli = true;
  if (auto r = state.screenshot.ParseArgs(argc, argv); !r) {
    std::fprintf(stderr, "%s\n", r.error().message.c_str());
    return 1;
  }
  host_cfg.fixed_frame_time = state.screenshot.Requested();

  mosaic::RuntimeHostCallbacks callbacks{};

  callbacks.on_init = [&state](mosaic::RuntimeHost &host) {
    return tps_sample::RunOnInit(state, host);
  };
  callbacks.on_resize = [&state](mosaic::RuntimeHost &host, u32 w, u32 h) {
    tps_sample::RunOnResize(state, host, w, h);
  };
  callbacks.on_fixed_update = [&state](mosaic::RuntimeHost &host, f64 fixed_dt) {
    tps_sample::RunOnFixedUpdate(state, host, fixed_dt);
  };
  callbacks.on_update = [&state](mosaic::RuntimeHost &host,
                                 const mosaic::RuntimeFrameState &frame) {
    tps_sample::RunOnUpdate(state, host, frame);
  };
  callbacks.on_render = [&state](mosaic::RuntimeHost &host,
                                 const mosaic::RuntimeFrameState &frame) {
    tps_sample::RunOnRender(state, host, frame);
  };
  callbacks.on_shutdown = [&state](mosaic::RuntimeHost &host) {
    tps_sample::RunOnShutdown(state, host);
  };

  mosaic::RuntimeHost host{};
  if (auto r = host.Run(host_cfg, std::move(callbacks), argc, argv); !r) {
    std::fprintf(stderr, "RuntimeHost::Run failed: %s\n", r.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}