#pragma once

#include <format>
#include <string>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

/// What the open scene holds and what it costs on the GPU, an App resource that the viewport keeps
/// up to date. A value is zero while nothing measures it.
struct SceneReport {
  u32 entities = 0u;
  u32 objects = 0u;   ///< Meshes of the scene that are to be drawn, before culling.
  u64 triangles = 0u; ///< Of those objects.
  u32 materials = 0u; ///< Different materials of those objects.
  u32 textures = 0u;  ///< Different textures of those materials.

  /// Draw commands of the active view's last frame. One indirect command can draw many objects.
  u32 draw_calls = 0u;
  u32 shadow_draw_calls = 0u;
  u32 width = 0u; ///< Of the active view's picture, in pixels.
  u32 height = 0u;

  u32 loaded_meshes = 0u;
  u32 loaded_textures = 0u;
  u64 geometry_bytes = 0u;      ///< Vertices and indices of the loaded meshes.
  u64 texture_bytes = 0u;       ///< Texels of the loaded textures, with their mips.
  u64 shadow_bytes = 0u;        ///< Shadow maps of the views.
  u64 device_used_bytes = 0u;   ///< Everything the process has on the GPU, as the driver reports.
  u64 device_budget_bytes = 0u; ///< What the driver says the process can have.
};

/// "512 KB", "12.5 MB" or "1.25 GB".
[[nodiscard]] inline std::string FormatBytes(u64 bytes) {
  constexpr f64 kStep = 1024.0;
  const f64 kilobytes = static_cast<f64>(bytes) / kStep;
  if (kilobytes < 1000.0) {
    return std::format("{:.0f} KB", kilobytes);
  }
  const f64 megabytes = kilobytes / kStep;
  if (megabytes < 1000.0) {
    return std::format("{:.1f} MB", megabytes);
  }
  return std::format("{:.2f} GB", megabytes / kStep);
}

} // namespace mosaic::editor
