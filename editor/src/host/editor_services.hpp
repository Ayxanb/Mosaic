#pragma once

#include <string>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/rhi/renderdoc_hook.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::editor {

/// The editor's own content: the engine pack, mosaic.editor.base and theme mods. Project content is
/// mounted elsewhere.
struct EditorContent {
  Assets assets{};
};

/// The editor's own places on disk, as UTF-8 directories.
struct EditorPaths {
  std::string program{}; ///< With the executable, its tools and its content.
  std::string user{};    ///< For files that can be made again, such as caches.
  std::string state{};   ///< For what the user left behind, such as layouts; empty keeps nothing.
};

/// How long the last complete frame took, from one BeginFrame of the window to the next. Zero when
/// there was none, as after the window was minimized.
struct FrameTimes {
  f32 frame_ms = 0.0f;
  f32 cpu_ms = 0.0f; ///< Without waiting for the GPU and the display.
};

/// The window's graphics objects, owned by the host and valid while modules are active.
struct GraphicsServices {
  rhi::RhiDevice &device;
  gfx::RenderContext &render;
  gfx::ShaderHotReloader &reloader;
  FrameTimes times{};
  /// Set to capture the frame being built; the host clears it once that frame was submitted.
  rhi::RenderDocHook *capture = nullptr;
};

} // namespace mosaic::editor
