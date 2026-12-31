#include "modules/editor_viewport/scene_counts.hpp"

#include <algorithm>
#include <vector>

namespace mosaic::editor {

namespace {

template <typename T> [[nodiscard]] u32 Distinct(std::vector<T> &values) {
  std::ranges::sort(values);
  return static_cast<u32>(std::ranges::unique(values).begin() - values.begin());
}

} // namespace

SceneCounts CountScene(const gfx_3d::GpuScene &scene) {
  SceneCounts counts{};
  std::vector<u64> materials;
  const auto add = [&](gfx_3d::MeshHandle mesh, gfx_3d::MaterialHandle material, u64 instances) {
    const gfx_3d::GpuMesh *const geometry = scene.GetMesh(mesh);
    if (geometry == nullptr) {
      return;
    }
    counts.objects += static_cast<u32>(instances);
    counts.triangles += instances * (geometry->index_count / 3u);
    if (scene.GetMaterial(material) != nullptr) {
      materials.push_back(u64{material.version} << 32u | material.index);
    }
  };
  for (const gfx_3d::RenderObject &object : scene.Queue()) {
    add(object.mesh, object.material, 1u);
  }
  for (const gfx_3d::InstancedBatch &batch : scene.InstancedBatches()) {
    add(batch.mesh, batch.material, batch.transforms.size());
  }
  counts.materials = Distinct(materials);

  std::vector<u32> textures;
  for (u32 i = 0u; i < counts.materials; ++i) {
    const gfx_3d::GpuMaterial &material =
        *scene.GetMaterial({static_cast<u32>(materials[i]), static_cast<u32>(materials[i] >> 32u)});
    for (const u32 slot :
         {material.albedo_bindless, material.normal_bindless, material.orm_bindless,
          material.emissive_bindless, material.height_bindless}) {
      if (slot != 0u) {
        textures.push_back(slot);
      }
    }
  }
  counts.textures = Distinct(textures);
  return counts;
}

} // namespace mosaic::editor
