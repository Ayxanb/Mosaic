#include "modules/editor_viewport/viewport.hpp"

#include <mosaic/gfx_3d/mesh_assets.hpp>

#include "host/editor_services.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_viewport/scene_counts.hpp"

namespace mosaic::editor {

namespace {

// Often enough to follow, seldom enough to read and to cost nothing.
constexpr f32 kMemorySeconds = 0.25f;

} // namespace

void Viewport::UpdateReport(f32 delta_seconds) {
  const SceneCounts counts = CountScene(scene_);
  report_.entities = static_cast<u32>(document_.World().EntityCount());
  report_.objects = counts.objects;
  report_.triangles = counts.triangles;
  report_.materials = counts.materials;
  report_.textures = counts.textures;

  // The counters of the last frame are complete by now, and the next one has not begun.
  View &active = *views_[active_];
  const bool drawn = active.scene_view.HasPipeline();
  report_.draw_calls = drawn ? active.scene_view.Stats().forward.draw_calls +
                                   active.scene_view.Stats().forward_transparent.draw_calls
                             : 0u;
  report_.shadow_draw_calls = drawn ? active.scene_view.Stats().shadow.draw_calls : 0u;
  report_.width = active.active_w;
  report_.height = active.active_h;

  report_age_ += delta_seconds;
  if (report_age_ < kMemorySeconds) {
    return;
  }
  report_age_ = 0.0f;
  const gfx_3d::MeshAssetsMemory assets = meshes_->Memory();
  report_.loaded_meshes = assets.meshes;
  report_.loaded_textures = assets.textures;
  report_.geometry_bytes = assets.geometry_bytes;
  report_.texture_bytes = assets.texture_bytes;
  report_.shadow_bytes = 0u;
  for (const auto &view : views_) {
    report_.shadow_bytes += view->scene_view.ShadowMapBytes();
  }
  const rhi::MemoryBudget budget = graphics_.device.QueryMemoryBudget();
  report_.device_used_bytes = budget.device_used_bytes;
  report_.device_budget_bytes = budget.device_budget_bytes;
}

} // namespace mosaic::editor
