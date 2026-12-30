#pragma once

#include <array>
#include <span>
#include <vector>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/assets/mesh_lods.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx {
class StagingUploader;
} // namespace mosaic::gfx

namespace mosaic::gfx_3d {

struct MeshTag {};
struct MaterialTag {};
/// Generational registry handles issued by GpuScene. Destroying an entry bumps its slot version, so
/// a handle kept past DestroyMesh, DestroyMaterial or DestroyAll resolves to nothing instead of the
/// slot's next occupant. A default handle is invalid.
using MeshHandle = mosaic::Handle<MeshTag>;
using MaterialHandle = mosaic::Handle<MaterialTag>;

/// Bindless vertex stream descriptor (16 bytes).
struct alignas(16) GpuVertexStreamDesc {
  u32 buffer_slot = 0u;
  u32 base_byte_offset = 0u;
  u32 stride_bytes = sizeof(assets::MeshVertex);
  u32 format_flags = 0u;
};
static_assert(sizeof(GpuVertexStreamDesc) == 16u);

/// A mesh known to GpuScene. Vertices are assets::MeshVertex (or a custom vertex_format_id) and
/// indices u32; the bounds are in local space.
struct GpuMesh {
  rhi::BufferHandle vertex_buffer{};
  rhi::BufferHandle index_buffer{};
  u32 vertex_count = 0;
  u32 index_count = 0;
  /// first_index and vertex_offset locate the mesh within shared buffers.
  u32 first_index = 0;
  i32 vertex_offset = 0;
  u32 vertex_buffer_slot = 0u;
  u32 vertex_format_id = 0u;
  glm::vec3 aabb_min{0.0f};
  glm::vec3 aabb_max{0.0f};
  /// Whether GpuScene destroys the buffers.
  bool owns_buffers = true;
  bool in_mega_buffer = false;
};

/// Initial size of GpuScene's shared vertex and index buffers, in elements (non-zero). memory
/// chooses host-written (Upload) or device-local.
struct MegaBufferConfig {
  u32 initial_vertex_capacity = 65536u;
  u32 initial_index_capacity = 262144u;
  rhi::MemoryAccess memory = rhi::MemoryAccess::Upload;
};

/// Material parameters and bindless slots; slot 0 means no texture. Slots are packed to 16 bits for
/// the shaders.
struct GpuMaterial {
  /// rgb: albedo tint, a: opacity.
  glm::vec4 base_color{1.0f};
  f32 metallic = 0.0f;
  f32 roughness = 0.5f;
  u32 albedo_bindless = 0;
  u32 normal_bindless = 0;
  f32 emissive_strength = 0.0f;
  bool receive_shadows = true;
  bool apply_fog = true;
  u32 orm_bindless = 0;
  u32 sampler_bindless = 0;
  f32 normal_scale = 1.0f;
  f32 uv_scale = 1.0f;
  /// AlphaBlend uses alpha blending and Additive uses additive blending (SRC_ALPHA, ONE).
  /// Neither casts shadows.
  gfx::MaterialBlendMode blend_mode = gfx::MaterialBlendMode::Opaque;
  f32 alpha_cutoff = 0.5f;
  bool double_sided = false;
  glm::vec3 emissive_color{1.0f};
  u32 emissive_bindless = 0u;
  /// Caller-owned replacement for the forward PBR pipeline of this material; empty uses the built-
  /// in one.
  rhi::PipelineHandle custom_pipeline{};
  /// Bindless slot passed to custom material shaders in the upper 16 bits of slots1.x.
  u32 custom_data_slot = 0u;
  /// Height map; this and the three fields below act only on the GPU-driven path. A
  /// tessellation_factor above 1 tessellates opaque single-sided materials.
  u32 height_bindless = 0u;
  f32 displacement_scale = 0.0f;
  f32 tessellation_factor = 0.0f;
  f32 parallax_scale = 0.0f;
};

/// Four directional shadow cascades.
struct CascadeShadowData {
  /// World to light clip space, Reverse-Z orthographic.
  std::array<glm::mat4, 4> light_vp{};
  /// View-space distance at which each cascade ends.
  std::array<f32, 4> split_depths{};
  /// World units per shadow texel.
  std::array<f32, 4> texel_sizes{};
  /// The camera the cascades were fitted to. Casters take their LOD from it, as the body does.
  glm::vec3 camera_pos{0.0f};
  f32 fovy_rad = 1.04719755f;
};

/// Fits four texel-snapped cascades to a perspective camera between near_z and far_z. light_dir is
/// the direction the light travels, shadow_map_res the size of one cascade in texels, and lambda
/// blends uniform (0) with logarithmic (1) splits.
[[nodiscard]] MOSAIC_GFX_3D_API CascadeShadowData ComputeCascadeMatrices(
    const glm::mat4 &camera_view, f32 fovy_rad, f32 aspect, f32 near_z, f32 far_z,
    const glm::vec3 &light_dir, u32 shadow_map_res = 2048u, f32 lambda = 0.75f);

inline constexpr u32 kMaxMeshLods = 4u;

/// One level of a LOD chain, listed from finest to coarsest. A level is chosen if the object's
/// screen coverage is at least min_screen_coverage or its distance at most max_distance; a
/// threshold of 0 is unused, and a level with neither always matches.
struct MeshLod {
  MeshHandle mesh{};
  /// Bounding sphere radius over half the view height at its distance.
  f32 min_screen_coverage = 0.0f;
  f32 max_distance = 0.0f;
};

/// One draw submission. Every pass picks the level of a non-empty LOD chain with SelectLodMesh. An
/// object without one gets that of its mesh, if GpuScene::SetMeshLods() gave it any.
struct RenderObject {
  glm::mat4 model{1.0f};
  MeshHandle mesh{};
  MaterialHandle material{};
  bool casts_shadow = true;
  u32 layer_mask = 0xFFFFFFFFu;
  /// Used for motion vectors only when has_prev_model is set.
  glm::mat4 prev_model{1.0f};
  bool has_prev_model = false;
  /// Bindless storage buffer slot of the previous frame's skinned vertices, for motion vectors; 0
  /// is none.
  u32 prev_skinned_vb_slot = 0u;
  std::array<MeshLod, kMaxMeshLods> lods{};
  u8 lod_count = 0u;
};

/// Batch of identical mesh and material instances rendered with one GpuObjectData and
/// per-instance transforms in GpuCullPass.
struct InstancedBatch {
  MeshHandle mesh{};
  MaterialHandle material{};
  std::vector<glm::mat4> transforms{};
  std::vector<glm::mat4> prev_transforms{};
  u32 layer_mask = 0xFFFFFFFFu;
  bool casts_shadow = true;
};

/// Advanced API: GpuMesh, the Mega functions and the external mesh functions may change in a minor
/// release. See docs/reference/versioning-and-abi.md.
///
/// Mesh and material registry plus the draw queue. Move-only and not thread-safe. The destructor
/// releases GPU buffers, so destroy it (or call DestroyAll) before the device.
class MOSAIC_GFX_3D_API GpuScene {
public:
  struct FrameStats {
    u32 submitted_objects = 0;
    u32 draw_calls = 0;
    u32 triangles = 0;
  };

  GpuScene() = default;
  GpuScene(const GpuScene &) = delete;
  GpuScene &operator=(const GpuScene &) = delete;
  GpuScene(GpuScene &&other) noexcept;
  GpuScene &operator=(GpuScene &&other) noexcept;
  ~GpuScene() noexcept;

  /// Creates shared vertex and index buffers that later uploads sub-allocate from, so different
  /// meshes can share one indirect draw. The buffers grow on demand, which changes their handles.
  /// Does nothing if already enabled; fails with InvalidArgument for a zero capacity.
  [[nodiscard]] VoidResult EnableMegaBuffer(rhi::RhiDevice &device,
                                            const MegaBufferConfig &cfg = {});
  [[nodiscard]] bool HasMegaBuffer() const noexcept {
    return mega_vb_.IsValid() && mega_ib_.IsValid();
  }
  [[nodiscard]] rhi::BoundBuffer MegaVertexBuffer() const noexcept { return mega_vb_; }
  [[nodiscard]] rhi::BoundBuffer MegaIndexBuffer() const noexcept { return mega_ib_; }
  [[nodiscard]] u32 MegaVertexCapacity() const noexcept { return mega_vertex_capacity_; }
  [[nodiscard]] u32 MegaIndexCapacity() const noexcept { return mega_index_capacity_; }
  [[nodiscard]] u32 MegaVertexUsed() const noexcept { return mega_vertex_used_; }
  [[nodiscard]] u32 MegaIndexUsed() const noexcept { return mega_index_used_; }

  /// Uploads through host-visible memory and computes the local bounds. Sub-allocates from the
  /// mega-buffer only if it is Upload memory, otherwise creates separate buffers. Fails with
  /// InvalidArgument for an empty mesh.
  [[nodiscard]] Result<MeshHandle> UploadMesh(rhi::RhiDevice &device,
                                              const assets::LoadedMesh &mesh);

  /// Records a staged upload into the mega-buffer when enabled, else into new device-local buffers,
  /// with the barriers for vertex input. An Upload mega-buffer is written at once, as by
  /// UploadMesh. The mesh is usable by work submitted after encoder.
  [[nodiscard]] Result<MeshHandle> UploadMeshDeviceLocal(rhi::RhiDevice &device,
                                                         gfx::StagingUploader &uploader,
                                                         rhi::CommandEncoder &encoder,
                                                         const assets::LoadedMesh &mesh);

  /// Registers caller-owned buffers, such as skinned or procedural output; they are never destroyed
  /// by the scene and must outlive the entry. aabb_min and aabb_max are taken as given. Fails with
  /// InvalidArgument without both buffers and non-zero vertex_count and index_count.
  [[nodiscard]] Result<MeshHandle> RegisterExternalMesh(const GpuMesh &mesh);

  /// Points an external mesh at another vertex buffer of the same layout and vertex count, such as
  /// this frame's skinned output. Passes read the scene when the graph executes, so call it before
  /// adding this frame's passes and not again until EndFrame returns. The bounds are not updated.
  [[nodiscard]] VoidResult SetExternalMeshVertexBuffer(MeshHandle mesh, rhi::BufferHandle buffer,
                                                       u32 vb_slot = 0u);

  /// Rewrites a host-visible mesh's vertices in place, after waiting for GPU reads of the buffer,
  /// and updates its vertex count and bounds. Fails for data larger than the buffer, and a pooled
  /// mesh cannot change its vertex count.
  [[nodiscard]] VoidResult UpdateMeshVertices(rhi::RhiDevice &device, MeshHandle mesh,
                                              std::span<const assets::MeshVertex> vertices);

  /// Replaces geometry of any size with new host-visible buffers, destroying owned ones once the
  /// GPU is done with them; the handle stays valid. A pooled mesh leaves the mega-buffer, an
  /// external mesh becomes owned. Levels of detail are gone, also after UpdateMeshStaged.
  [[nodiscard]] VoidResult UpdateMeshDynamic(rhi::RhiDevice &device, MeshHandle mesh,
                                             std::span<const assets::MeshVertex> vertices,
                                             std::span<const u32> indices);

  /// Replaces a live mesh's geometry via copy-on-write without blocking on WaitForBufferReuse.
  /// Device mega-buffer: allocates new ranges, stages uploads with barriers, swaps offsets/bounds,
  /// and defers old ranges via RecycleMegaRanges. Upload mega-buffer: allocates new ranges, copies
  /// and flushes on the CPU, swaps, and defers old ranges. Non-pooled: allocates new device-local
  /// buffers, stages uploads, deferred-destroys old owned buffers, and swaps. Leaves the mesh
  /// untouched on failure.
  [[nodiscard]] VoidResult UpdateMeshStaged(rhi::RhiDevice &device, gfx::StagingUploader &uploader,
                                            rhi::CommandEncoder &encoder, MeshHandle mesh,
                                            std::span<const assets::MeshVertex> vertices,
                                            std::span<const u32> indices);

  /// Draws every object of an uploaded mesh with one of these ranges of its indices, chosen so that
  /// MeshLodRange::error stays below a pixel on a screen of 1080 lines. The first starts at index 0
  /// and is also what the mesh itself draws from now on; the errors must not decrease. An empty
  /// span goes back to all of the indices. The levels are released with the mesh.
  [[nodiscard]] VoidResult SetMeshLods(MeshHandle mesh,
                                       std::span<const assets::MeshLodRange> levels);
  /// The chain that Submit() gives to objects of the mesh, empty if there is none. Valid until a
  /// mesh is registered or changed.
  [[nodiscard]] std::span<const MeshLod> MeshLods(MeshHandle mesh) const noexcept;

  /// Destroys owned buffers (deferred) and frees the slot. A pooled mesh defers its mega-buffer
  /// ranges via RecycleMegaRanges until GPU work reading those buffers completes, without stalling.
  [[nodiscard]] VoidResult DestroyMesh(rhi::RhiDevice &device, MeshHandle mesh);

  /// Registers a material, reusing freed slots.
  [[nodiscard]] Result<MaterialHandle> CreateMaterial(const GpuMaterial &mat);

  /// Replaces a live material; a stale handle is InvalidArgument.
  [[nodiscard]] VoidResult UpdateMaterial(MaterialHandle material, const GpuMaterial &mat);

  /// Frees a live material's slot; a stale handle is InvalidArgument.
  [[nodiscard]] VoidResult DestroyMaterial(MaterialHandle material);

  /// Appends to the queue, which persists until ClearQueue. Passes read it while the graph
  /// executes.
  void Submit(const RenderObject &obj);

  /// Submits an instanced batch sharing one mesh and material. Empty transforms are ignored.
  /// Persists until ClearQueue.
  void SubmitInstanced(MeshHandle mesh, MaterialHandle material,
                       std::span<const glm::mat4> transforms,
                       std::span<const glm::mat4> prev_transforms = {},
                       u32 layer_mask = 0xFFFFFFFFu, bool casts_shadow = true);

  void ClearQueue();

  [[nodiscard]] const std::vector<RenderObject> &Queue() const;
  [[nodiscard]] const std::vector<InstancedBatch> &InstancedBatches() const noexcept;
  /// Null for an invalid or stale handle. The pointer is invalidated by registering another mesh.
  [[nodiscard]] const GpuMesh *GetMesh(MeshHandle mesh) const;
  /// Null for an invalid or stale handle. The pointer is invalidated by creating another material.
  [[nodiscard]] const GpuMaterial *GetMaterial(MaterialHandle material) const;

  /// Destroys owned buffers and the mega-buffer and empties the registries and queue. The overload
  /// without a device uses the one of the last upload.
  void DestroyAll(rhi::RhiDevice &device) noexcept;
  void DestroyAll() noexcept;

private:
  struct FreeRange {
    u32 offset = 0u;
    u32 count = 0u;
  };
  struct PendingRange {
    u32 offset = 0u;
    u32 count = 0u;
    std::array<u64, 3> fences{};
  };

  /// The levels of a mesh. All but the first are meshes of their own that share its buffers.
  struct MeshLevels {
    std::array<MeshLod, kMaxMeshLods> lods{};
    u32 count = 0u;
    u32 index_count = 0u;  // of all levels together
    bool borrowed = false; // the mesh is a level of another one
  };

  [[nodiscard]] MeshHandle AllocateMeshSlot(const GpuMesh &gpu_mesh);
  void FreeMeshSlot(u32 idx);
  /// Whether the handle is live and not one of the levels, which only change with their mesh.
  [[nodiscard]] bool IsChangeable(MeshHandle mesh) const noexcept;
  void DropLevels(u32 idx);
  [[nodiscard]] MaterialHandle AllocateMaterialSlot(const GpuMaterial &mat);
  [[nodiscard]] static bool TryAllocRange(std::vector<FreeRange> &ranges, u32 count,
                                          u32 &out_offset) noexcept;
  static void FreeRangeBlock(std::vector<FreeRange> &ranges, u32 offset, u32 count);
  void ReclaimPendingRanges(rhi::RhiDevice &device, rhi::BufferHandle buffer,
                            std::vector<PendingRange> &pending, std::vector<FreeRange> &free_list,
                            u32 &used) noexcept;
  static void FlushPendingRanges(std::vector<PendingRange> &pending,
                                 std::vector<FreeRange> &free_list, u32 &used) noexcept;
  [[nodiscard]] VoidResult GrowMegaVertexBuffer(rhi::RhiDevice &device, u32 min_capacity,
                                                rhi::CommandEncoder *encoder);
  [[nodiscard]] VoidResult GrowMegaIndexBuffer(rhi::RhiDevice &device, u32 min_capacity,
                                               rhi::CommandEncoder *encoder);
  [[nodiscard]] Result<u32> AllocMegaVertices(rhi::RhiDevice &device, u32 count,
                                              rhi::CommandEncoder *encoder);
  [[nodiscard]] Result<u32> AllocMegaIndices(rhi::RhiDevice &device, u32 count,
                                             rhi::CommandEncoder *encoder);
  void ReleaseMegaBuffers(rhi::RhiDevice &device) noexcept;
  void ReleaseRegistries() noexcept;
  /// Defers mega-buffer ranges until GPU work reading those buffers completes, without stalling.
  [[nodiscard]] VoidResult RecycleMegaRanges(rhi::RhiDevice &device, u32 idx);

  rhi::RhiDevice *device_ = nullptr;
  rhi::BoundBuffer mega_vb_{};
  rhi::BoundBuffer mega_ib_{};
  rhi::MemoryAccess mega_memory_ = rhi::MemoryAccess::Upload;
  u32 mega_vertex_capacity_ = 0u;
  u32 mega_index_capacity_ = 0u;
  u32 mega_vertex_used_ = 0u;
  u32 mega_index_used_ = 0u;
  std::vector<FreeRange> free_vertex_ranges_;
  std::vector<FreeRange> free_index_ranges_;
  std::vector<PendingRange> pending_vertex_frees_;
  std::vector<PendingRange> pending_index_frees_;
  std::vector<GpuMesh> meshes_;
  std::vector<MeshLevels> mesh_levels_; // parallel to meshes_
  std::vector<u8> mesh_alive_;
  std::vector<u32> mesh_versions_;
  std::vector<u32> free_mesh_slots_;
  std::vector<GpuMaterial> materials_;
  std::vector<u8> material_alive_;
  std::vector<u32> material_versions_;
  std::vector<u32> free_material_slots_;
  std::vector<RenderObject> queue_;
  std::vector<InstancedBatch> instanced_batches_;
};

/// The LOD mesh for obj seen from cam_pos with vertical field of view fovy_rad; obj.mesh when there
/// is no chain, and the last valid level when none matches. out_lod_level receives the chosen
/// index.
[[nodiscard]] MOSAIC_GFX_3D_API MeshHandle SelectLodMesh(const RenderObject &obj,
                                                         const GpuScene &scene,
                                                         const glm::vec3 &cam_pos, f32 fovy_rad,
                                                         u32 *out_lod_level = nullptr) noexcept;

} // namespace mosaic::gfx_3d

MOSAIC_REFLECT_BEGIN(::mosaic::gfx_3d::MeshHandle)
MOSAIC_REFLECT_FIELD(index)
MOSAIC_REFLECT_FIELD(version)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::mosaic::gfx_3d::MaterialHandle)
MOSAIC_REFLECT_FIELD(index)
MOSAIC_REFLECT_FIELD(version)
MOSAIC_REFLECT_END()
