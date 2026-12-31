#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>

namespace mosaic::editor {

/// What the draw queue of a GpuScene holds; each instance of a batch is an object.
struct SceneCounts {
  u32 objects = 0u;
  u64 triangles = 0u;
  u32 materials = 0u; ///< Different ones.
  u32 textures = 0u;  ///< Different ones that those materials name.
};

[[nodiscard]] SceneCounts CountScene(const gfx_3d::GpuScene &scene);

} // namespace mosaic::editor
