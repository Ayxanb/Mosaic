#pragma once
#include <string>
#include <mosaic/base/defines.hpp>
#include <mosaic/math/aabb.hpp>
namespace mosaic::ecs {
/// Identity and bounds of the mesh an entity uses. local_aabb is in the entity's local space;
/// source_mesh_index is U32_MAX when unknown. Physics uses source_path and the index to share
/// cooked shapes.
struct MeshComponent {
  std::string source_path;
  world::AABB local_aabb;
  u32 vertex_count = 0;
  u32 index_count = 0;
  u32 source_mesh_index = U32_MAX;
};
} // namespace mosaic::ecs
