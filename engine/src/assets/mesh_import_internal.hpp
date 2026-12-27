#pragma once

/* Shared contracts between the glTF runtime loader and the development-only
   source importer, so both produce identical skin weights and clip ordering. */

#include <mosaic/assets/mesh_loader.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mosaic::assets::detail {

/* Where the files that a document names are read from. A null `assets` rejects
   external buffers and leaves external images and material files out. */
struct UriSource {
  const Assets *assets = nullptr;
  std::string_view base_dir; /* virtual directory of the document, may be empty */
};

[[nodiscard]] Result<LoadedMesh> LoadGltfMesh(std::span<const u8> bytes, const UriSource &source);
[[nodiscard]] Result<std::vector<AnimationClip>> LoadGltfClips(std::span<const u8> bytes,
                                                               const SkeletonAsset &target_skeleton,
                                                               const UriSource &source);

#if defined(MOSAIC_HAS_ASSIMP) && MOSAIC_HAS_ASSIMP
[[nodiscard]] Result<LoadedMesh> ImportMeshFromMemory(std::span<const u8> bytes,
                                                      std::string_view format_hint,
                                                      const UriSource &source) noexcept;
[[nodiscard]] Result<std::vector<AnimationClip>>
ImportClipsFromMemory(std::span<const u8> bytes, std::string_view format_hint,
                      const SkeletonAsset &target_skeleton) noexcept;
#endif

[[nodiscard]] inline std::string_view StripBoneNamespace(std::string_view name) noexcept {
  const size_t colon = name.rfind(':');
  if (colon != std::string_view::npos && colon + 1u < name.size()) {
    return name.substr(colon + 1u);
  }
  return name;
}

/* Maps animation channel names onto a skeleton: exact joint name first, then
   the name without its "namespace:" prefix. */
class JointNameMap {
public:
  explicit JointNameMap(const SkeletonAsset &skeleton) {
    exact_.reserve(skeleton.joint_names.size());
    stripped_.reserve(skeleton.joint_names.size());
    for (u32 i = 0u; i < skeleton.JointCount(); ++i) {
      exact_.emplace(skeleton.joint_names[i], i);
      stripped_.emplace(StripBoneNamespace(skeleton.joint_names[i]), i);
    }
  }

  [[nodiscard]] const u32 *Find(std::string_view name) const {
    if (const auto it = exact_.find(name); it != exact_.end()) {
      return &it->second;
    }
    const auto it = stripped_.find(StripBoneNamespace(name));
    return it != stripped_.end() ? &it->second : nullptr;
  }

private:
  std::unordered_map<std::string_view, u32> exact_;
  std::unordered_map<std::string_view, u32> stripped_;
};

/* Prefer real animated takes over 0-duration static takes. */
inline void SortClipsByRelevance(std::vector<AnimationClip> &clips) {
  std::stable_sort(clips.begin(), clips.end(),
                   [](const AnimationClip &lhs, const AnimationClip &rhs) {
                     const bool lhs_has_dur = lhs.duration > 1e-4f;
                     const bool rhs_has_dur = rhs.duration > 1e-4f;
                     if (lhs_has_dur != rhs_has_dur) {
                       return lhs_has_dur;
                     }
                     if (lhs.tracks.size() != rhs.tracks.size()) {
                       return lhs.tracks.size() > rhs.tracks.size();
                     }
                     return lhs.duration > rhs.duration;
                   });
}

/* Keeps the four heaviest influences of one vertex and quantizes them to u8
   weights that sum to 255. */
struct VertexInfluences {
  u16 joints[4]{0, 0, 0, 0};
  f32 weights[4]{0.0f, 0.0f, 0.0f, 0.0f};
  u32 count = 0u;

  void Add(u16 joint_idx, f32 weight) noexcept {
    if (weight <= 0.0f || !std::isfinite(weight)) {
      return;
    }

    for (u32 i = 0u; i < count; ++i) {
      if (joints[i] == joint_idx) {
        weights[i] += weight;
        return;
      }
    }

    if (count < 4u) {
      joints[count] = joint_idx;
      weights[count] = weight;
      ++count;
      return;
    }

    u32 min_idx = 0u;
    for (u32 i = 1u; i < 4u; ++i) {
      if (weights[i] < weights[min_idx]) {
        min_idx = i;
      }
    }
    if (weight > weights[min_idx]) {
      joints[min_idx] = joint_idx;
      weights[min_idx] = weight;
    }
  }

  [[nodiscard]] MeshSkinWeight Quantize() noexcept {
    for (u32 i = 0u; i < count; ++i) {
      for (u32 j = i + 1u; j < count; ++j) {
        if (weights[j] > weights[i]) {
          std::swap(weights[i], weights[j]);
          std::swap(joints[i], joints[j]);
        }
      }
    }

    f32 total = 0.0f;
    for (u32 i = 0u; i < count; ++i) {
      total += weights[i];
    }

    MeshSkinWeight sw;
    if (total > 0.0f) {
      i32 sum = 0;
      for (u32 i = 0u; i < count; ++i) {
        sw.joints[i] = joints[i];
        const f32 scaled = (weights[i] / total) * 255.0f;
        const i32 q = std::clamp(static_cast<i32>(std::lround(scaled)), 0, 255);
        sw.weights[i] = static_cast<u8>(q);
        sum += q;
      }
      const i32 diff = 255 - sum;
      sw.weights[0] = static_cast<u8>(std::clamp(static_cast<i32>(sw.weights[0]) + diff, 0, 255));
    }
    return sw;
  }
};

} /* namespace mosaic::assets::detail */
