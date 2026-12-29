/* Playable First-Person Arena Sample for Mosaic Engine.
   Built on mosaic::RuntimeHost, mosaic::gfx::RenderContext, FrameGraph,
   GpuScene, and composable opt-in passes with EcsRuntime, Input module, Jolt
   Physics, Scene PrefabRegistry instantiation, buffered input actions,
   miniaudio 3D Runtime, procedural bindless PBR maps, GPU frustum culling,
   procedural cubemap IBL, 4-cascade stabilized CSM, Clustered Forward+
   lighting, SSAO, HDR Bloom + ACES post-processing, autonomous AI patrol/chase
   sentinels, live CPU/VRAM telemetry HUD, DebugDraw, and 2D HUD overlays. */

#include "fps_state.hpp"

int main(int argc, char **argv) {
  mosaic::RuntimeHostConfig host_cfg{};
  host_cfg.title = "Mosaic Engine - FPS Arena Sample (1100x900)";
  host_cfg.width = 1100u;
  host_cfg.height = 900u;
  host_cfg.resizable = true;
  host_cfg.fixed_dt = 1.0 / 60.0;
  host_cfg.target_fps = 120.0;

  fps_sample::FpsSampleState state{};
  state.argv0 = (argc > 0) ? argv[0] : nullptr;
  /* `--mod <name>` (repeatable) mounts content/mods/<name> over the sample. */
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::string_view(argv[i]) == "--mod") {
      state.mods.emplace_back(argv[++i]);
    }
  }
  if (auto r = state.screenshot.ParseArgs(argc, argv); !r) {
    std::fprintf(stderr, "%s\n", r.error().message.c_str());
    return 1;
  }
  host_cfg.fixed_frame_time = state.screenshot.Requested();

  mosaic::RuntimeHost host;
  if (auto res = host.Run(host_cfg, mosaic::BindCallbacks(state), argc, argv); !res) {
    std::fprintf(stderr, "RuntimeHost::Run failed: %s\n", res.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}
