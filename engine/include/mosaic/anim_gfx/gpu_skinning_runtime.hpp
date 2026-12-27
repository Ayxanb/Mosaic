#pragma once

#include <array>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::anim_gfx {

/// Per-vertex 4-bone skinning influences matching skinning.slang SkinWeights; packed_weights holds
/// four UNORM8 weights, the first in the low byte.
struct GpuSkinWeights {
  u32 joints[4]{0u, 0u, 0u, 0u};
  u32 packed_weights = 0u;
};
static_assert(sizeof(GpuSkinWeights) == 20u);

/// Push constants matching skinning.slang SkinningPush (ScalarDataLayout). The slots are
/// StorageBuffer bindless indices.
struct SkinningPush {
  u32 vertex_count = 0u;
  u32 bone_offset = 0u;
  u32 src_vertices_slot = 0u;
  u32 skin_weights_slot = 0u;
  u32 bone_matrices_slot = 0u;
  u32 dst_vertices_slot = 0u;
};
static_assert(sizeof(SkinningPush) == 24u);

/// Holds the bind pose, skin weights, indices, bone palette ring and the two skinned vertex buffers
/// of one skinned mesh. GpuSkinningPass alternates between the two, so the previous frame's pose
/// stays readable for motion vectors. Static geometry lives in device-local memory uploaded through
/// a staging buffer. The destructor releases nothing: call Destroy before the device goes away.
class MOSAIC_ANIM_GFX_API GpuSkinnedMesh {
public:
  static constexpr u32 kFramesInFlight = 3u;
  static constexpr u32 kSkinnedBuffers = kFramesInFlight + 1u;

  GpuSkinnedMesh() = default;
  GpuSkinnedMesh(const GpuSkinnedMesh &) = delete;
  GpuSkinnedMesh &operator=(const GpuSkinnedMesh &) = delete;
  GpuSkinnedMesh(GpuSkinnedMesh &&other) noexcept;
  GpuSkinnedMesh &operator=(GpuSkinnedMesh &&other) noexcept;
  ~GpuSkinnedMesh() = default;

  /// Replaces any previous mesh and blocks until the upload finishes. skin_weights must match
  /// bind_vertices in size; weights are renormalized, and a weighted joint index of max_bones or
  /// more is an error.
  [[nodiscard]] Result<void> Create(rhi::RhiDevice &device,
                                    std::span<const assets::MeshVertex> bind_vertices,
                                    std::span<const assets::MeshSkinWeight> skin_weights,
                                    std::span<const u32> indices, u32 max_bones);

  void Destroy(rhi::RhiDevice &device);

  /// The buffer this frame is skinned into, valid from GpuSkinningPass::AddToGraph on. It changes
  /// between frames: draws must rebind it (GpuScene::SetExternalMeshVertexBuffer). The layout is
  /// assets::MeshVertex.
  [[nodiscard]] rhi::BufferHandle SkinnedVertexBuffer() const noexcept { return dst_vbs_[write_]; }
  /// StorageBuffer slot matching SkinnedVertexBuffer() for bindless vertex fetch.
  [[nodiscard]] u32 SkinnedVertexBufferSlot() const noexcept { return dst_vb_slots_[write_]; }
  /// StorageBuffer slot holding the previous submitted frame's vertices, for
  /// RenderObject::prev_skinned_vb_slot. Zero until a second frame is skinned.
  [[nodiscard]] u32 PreviousSkinnedVertexSlot() const noexcept { return previous_slot_; }
  [[nodiscard]] rhi::BufferHandle IndexBuffer() const noexcept { return ib_; }
  [[nodiscard]] u32 VertexCount() const noexcept { return vertex_count_; }
  [[nodiscard]] u32 IndexCount() const noexcept { return index_count_; }
  [[nodiscard]] bool IsValid() const noexcept { return vertex_count_ > 0u && index_count_ > 0u; }

private:
  friend class GpuSkinningPass;

  rhi::BufferHandle src_vb_{};
  rhi::BufferHandle weights_buf_{};
  rhi::BufferHandle ib_{};
  std::array<rhi::BufferHandle, kFramesInFlight> bones_bufs_{};
  std::array<rhi::BufferHandle, kSkinnedBuffers> dst_vbs_{};
  std::array<rhi::TimelinePoint, kFramesInFlight> slot_fences_{};

  u32 src_vb_slot_ = 0u;
  u32 weights_buf_slot_ = 0u;
  std::array<u32, kFramesInFlight> bones_buf_slots_{};
  std::array<u32, kSkinnedBuffers> dst_vb_slots_{};
  u32 frame_cursor_ = 0u;
  u32 write_ = 0u;     // dst buffer of the frame being built
  u32 submitted_ = 0u; // dst buffer of the last submitted frame
  u32 previous_slot_ = 0u;
  bool has_history_ = false;

  u32 vertex_count_ = 0u;
  u32 index_count_ = 0u;
  u32 max_bones_ = 0u;
};

/// Creation descriptor for GpuSkinningPass.
struct GpuSkinningDesc {
  std::string_view shader_path = "assets/shaders/skinning.compute.spv";
};

/// One skinned mesh and its pose for this frame.
struct GpuSkinningEntry {
  GpuSkinnedMesh *mesh = nullptr;
  /// Skinning palette of 1 to max_bones matrices; copied by AddToGraph.
  std::span<const glm::mat4> bone_matrices{};
};

/// Per-frame inputs of GpuSkinningPass. A mesh appears at most once, and every mesh must stay alive
/// and unmoved until RenderContext::EndFrame returns.
struct GpuSkinningInput {
  std::span<const GpuSkinningEntry> entries{};
};

/// Compute skeletal skinning of any number of meshes behind one barrier pair. The device must
/// outlive the pass.
class MOSAIC_ANIM_GFX_API GpuSkinningPass {
public:
  GpuSkinningPass() = default;
  GpuSkinningPass(const GpuSkinningPass &) = delete;
  GpuSkinningPass &operator=(const GpuSkinningPass &) = delete;
  GpuSkinningPass(GpuSkinningPass &&other) noexcept;
  GpuSkinningPass &operator=(GpuSkinningPass &&other) noexcept;
  ~GpuSkinningPass() noexcept;

  [[nodiscard]] static Result<GpuSkinningPass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                      const GpuSkinningDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return static_cast<bool>(pipeline_); }

  /// Uploads each pose and adds the skinning pass, waiting for the GPU if a mesh's palette slot is
  /// still in use. Returns one handle per entry for the skinned vertex buffer, to pass as
  /// Forward3DFrameInput::geometry_reads; the span is valid until the next call. A bad entry fails
  /// the frame.
  [[nodiscard]] std::span<const gfx::GraphHandle> AddToGraph(gfx::FrameBuilder &frame,
                                                             const GpuSkinningInput &input);

private:
  rhi::RhiDevice *device_ = nullptr;
  rhi::ShaderHandle shader_{};
  rhi::PipelineHandle pipeline_{};
  std::vector<gfx::GraphHandle> outputs_{};
};

} // namespace mosaic::anim_gfx
