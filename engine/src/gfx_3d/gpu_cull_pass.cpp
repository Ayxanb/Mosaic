#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <numeric>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/base/hash.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/gfx/pass.hpp>
#include <mosaic/platform/filesystem.hpp>

namespace mosaic::gfx_3d {

namespace {

[[nodiscard]] glm::vec4 NormalizePlane(glm::vec4 plane) noexcept {
  const f32 len = glm::length(glm::vec3(plane));
  if (len > 1e-8f) {
    plane /= len;
  }
  return plane;
}

[[nodiscard]] u8 SelectPipelineVariant(const GpuMaterial *mat) noexcept {
  if (mat == nullptr)
    return 0u;
  if (mat->blend_mode == gfx::MaterialBlendMode::Additive)
    return mat->double_sided ? 6u : 5u;
  if (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend)
    return mat->double_sided ? 3u : 2u;
  if (mat->blend_mode == gfx::MaterialBlendMode::Opaque && !mat->double_sided &&
      mat->tessellation_factor > 1.0f && mat->height_bindless != 0u)
    return 4u;
  return mat->double_sided ? 1u : 0u;
}

[[nodiscard]] bool IsBlended(const GpuMaterial *mat) noexcept {
  return mat != nullptr && (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend ||
                            mat->blend_mode == gfx::MaterialBlendMode::Additive);
}

[[nodiscard]] u8 SelectShadowVariant(const GpuMaterial *mat) noexcept {
  if (mat == nullptr || mat->blend_mode != gfx::MaterialBlendMode::AlphaClip ||
      mat->alpha_cutoff <= 0.0f || mat->albedo_bindless == 0u || mat->sampler_bindless == 0u)
    return 0u;
  return mat->double_sided ? 2u : 1u;
}

/* Null unless the mesh can be drawn. */
[[nodiscard]] const GpuMesh *DrawableMesh(const GpuScene &scene, MeshHandle handle) noexcept {
  const GpuMesh *mesh = scene.GetMesh(handle);
  return mesh != nullptr && mesh->vertex_buffer && mesh->index_buffer && mesh->index_count != 0u
             ? mesh
             : nullptr;
}

[[nodiscard]] bool HasValidLocalAabb(const glm::vec3 &local_min,
                                     const glm::vec3 &local_max) noexcept {
  const glm::vec3 extent = local_max - local_min;
  return (extent.x >= 0.0f && extent.y >= 0.0f && extent.z >= 0.0f) &&
         ((extent.x + extent.y + extent.z) > 1e-6f);
}

[[nodiscard]] GpuObjectData BuildGpuObjectData(const RenderObject &obj, const GpuMaterial *mat,
                                               u32 lod_level) noexcept {
  const glm::vec3 albedo = (mat != nullptr) ? glm::vec3(mat->base_color) : glm::vec3{1.0f};
  const f32 base_alpha = (mat != nullptr) ? mat->base_color.a : 1.0f;
  const f32 roughness = (mat != nullptr) ? mat->roughness : 0.5f;
  const f32 metallic = (mat != nullptr) ? mat->metallic : 0.0f;
  const f32 emissive_strength = (mat != nullptr) ? mat->emissive_strength : 0.0f;
  const glm::vec3 emissive_col =
      (mat != nullptr) ? mat->emissive_color : glm::vec3{1.0f, 1.0f, 1.0f};
  const f32 uv_scale = (mat != nullptr) ? mat->uv_scale : 1.0f;
  const f32 normal_scale = (mat != nullptr) ? mat->normal_scale : 1.0f;
  const f32 alpha_cutoff = (mat != nullptr) ? mat->alpha_cutoff : 0.5f;
  const u32 albedo_slot = (mat != nullptr) ? mat->albedo_bindless : 0u;
  const u32 normal_slot = (mat != nullptr) ? mat->normal_bindless : 0u;
  const u32 orm_slot = (mat != nullptr) ? mat->orm_bindless : 0u;
  const u32 sampler_slot = (mat != nullptr) ? mat->sampler_bindless : 0u;
  const u32 custom_data_slot = (mat != nullptr) ? mat->custom_data_slot : 0u;
  const u32 emissive_slot = (mat != nullptr) ? mat->emissive_bindless : 0u;
  const u32 height_slot = (mat != nullptr) ? mat->height_bindless : 0u;
  const f32 disp_scale = (mat != nullptr) ? mat->displacement_scale : 0.0f;
  const f32 tess_factor = (mat != nullptr) ? mat->tessellation_factor : 0.0f;
  const f32 parallax_scale = (mat != nullptr) ? mat->parallax_scale : 0.0f;

  u32 flags = 0u;
  if (mat != nullptr) {
    if (!mat->receive_shadows) {
      flags |= kForwardFlagSkipShadowReceive;
    }
    if (!mat->apply_fog) {
      flags |= kForwardFlagSkipFog;
    }
    if (mat->blend_mode == gfx::MaterialBlendMode::AlphaClip) {
      flags |= kForwardFlagAlphaClip;
    } else if (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend ||
               mat->blend_mode == gfx::MaterialBlendMode::Additive) {
      flags |= kForwardFlagAlphaBlend;
    }
    if (mat->double_sided) {
      flags |= kForwardFlagDoubleSided;
    }
    if (mat->parallax_scale > 0.0f && mat->height_bindless != 0u) {
      flags |= kForwardFlagParallax;
    }
  }

  const u32 transparency_unorm16 =
      static_cast<u32>(std::clamp(1.0f - base_alpha, 0.0f, 1.0f) * 65535.0f + 0.5f);
  const u32 flags_packed = (flags & 0xFFFFu) | ((transparency_unorm16 & 0xFFFFu) << 16u);
  const u32 alpha_cutoff_unorm16 =
      static_cast<u32>(std::clamp(alpha_cutoff, 0.0f, 1.0f) * 65535.0f + 0.5f);
  const u32 emissive_and_cutoff =
      (emissive_slot & 0xFFFFu) | ((alpha_cutoff_unorm16 & 0xFFFFu) << 16u);
  const u32 sampler_and_custom = (sampler_slot & 0xFFFFu) | ((custom_data_slot & 0xFFFFu) << 16u);
  const u32 albedo_and_height = (albedo_slot & 0xFFFFu) | ((height_slot & 0xFFFFu) << 16u);
  const u32 tess_u8 = static_cast<u32>(std::clamp(tess_factor, 0.0f, 64.0f) + 0.5f);
  const f32 packed_disp =
      (tess_factor > 1.0f) ? disp_scale : ((parallax_scale > 0.0f) ? parallax_scale : disp_scale);
  const u32 disp_u16 = static_cast<u32>(std::clamp(packed_disp, 0.0f, 1.0f) * 65535.0f + 0.5f);
  const u32 lod_and_tess =
      (lod_level & 0xFFu) | ((tess_u8 & 0xFFu) << 8u) | ((disp_u16 & 0xFFFFu) << 16u);

  GpuObjectData out{};
  out.model = obj.model;
  out.prev_model = obj.has_prev_model ? obj.prev_model : obj.model;
  out.base_color = glm::vec4(albedo, roughness);
  out.emissive_color = glm::vec4(emissive_col, emissive_strength);
  out.material_params = glm::vec4(0.0f, metallic, uv_scale, normal_scale);
  out.tex_slots = glm::uvec4(albedo_and_height, normal_slot, orm_slot, emissive_and_cutoff);
  out.meta = glm::uvec4(sampler_and_custom, flags_packed, lod_and_tess, obj.prev_skinned_vb_slot);
  return out;
}

} /* namespace */

std::array<glm::vec4, 6> ExtractFrustumPlanesReverseZ(const glm::mat4 &view_proj) noexcept {
  const glm::vec4 row0{view_proj[0][0], view_proj[1][0], view_proj[2][0], view_proj[3][0]};
  const glm::vec4 row1{view_proj[0][1], view_proj[1][1], view_proj[2][1], view_proj[3][1]};
  const glm::vec4 row2{view_proj[0][2], view_proj[1][2], view_proj[2][2], view_proj[3][2]};
  const glm::vec4 row3{view_proj[0][3], view_proj[1][3], view_proj[2][3], view_proj[3][3]};

  return {
      NormalizePlane(row3 + row0), /* Left   (x >= -w) */
      NormalizePlane(row3 - row0), /* Right  (x <=  w) */
      NormalizePlane(row3 + row1), /* Bottom (y >= -w) */
      NormalizePlane(row3 - row1), /* Top    (y <=  w) */
      NormalizePlane(row2),        /* Far    (z >=  0) */
      NormalizePlane(row3 - row2), /* Near   (z <=  w) */
  };
}

std::pair<glm::vec3, glm::vec3> TransformAabb(const glm::vec3 &local_min,
                                              const glm::vec3 &local_max,
                                              const glm::mat4 &model) noexcept {
  const glm::vec3 lo = glm::min(local_min, local_max);
  const glm::vec3 hi = glm::max(local_min, local_max);

  glm::vec3 world_min{model[3][0], model[3][1], model[3][2]};
  glm::vec3 world_max = world_min;

  for (int col = 0; col < 3; ++col) {
    for (int row = 0; row < 3; ++row) {
      const f32 m = model[col][row];
      const f32 a = m * lo[col];
      const f32 b = m * hi[col];
      world_min[row] += std::min(a, b);
      world_max[row] += std::max(a, b);
    }
  }

  return {world_min, world_max};
}

bool IsAabbVisible(const std::array<glm::vec4, 6> &planes, const glm::vec3 &aabb_min,
                   const glm::vec3 &aabb_max) noexcept {
  for (const glm::vec4 &plane : planes) {
    const glm::vec3 p_vertex{
        plane.x >= 0.0f ? aabb_max.x : aabb_min.x,
        plane.y >= 0.0f ? aabb_max.y : aabb_min.y,
        plane.z >= 0.0f ? aabb_max.z : aabb_min.z,
    };
    if (glm::dot(glm::vec3(plane), p_vertex) + plane.w < 0.0f) {
      return false;
    }
  }
  return true;
}

namespace {

constexpr u32 kNone = std::numeric_limits<u32>::max();

/* A frustum the GPU culls against, and the squared box diagonal below which it draws nothing. */
struct CullView {
  std::array<glm::vec4, 6> planes{};
  f32 min_diagonal_sq = 0.0f;
};

/* Slightly wider than the test in cull.slang, so that a box which the GPU would draw is never lost
   to different rounding. */
[[nodiscard]] CullView MakeCullView(const std::array<glm::vec4, 6> &planes,
                                    f32 min_diagonal) noexcept {
  CullView view{.planes = planes, .min_diagonal_sq = 0.999f * min_diagonal * min_diagonal};
  for (glm::vec4 &plane : view.planes) {
    plane.w += 0.01f + 1e-6f * std::abs(plane.w);
  }
  return view;
}

[[nodiscard]] bool IsVisibleInAny(std::span<const CullView> views, const glm::vec3 &box_min,
                                  const glm::vec3 &box_max) noexcept {
  const glm::vec3 diagonal = box_max - box_min;
  const f32 diagonal_sq = glm::dot(diagonal, diagonal);
  return std::ranges::any_of(views, [&](const CullView &view) {
    return diagonal_sq >= view.min_diagonal_sq && IsAabbVisible(view.planes, box_min, box_max);
  });
}

} /* namespace */

/* The CPU side of a cull over the scene, kept between frames for its memory. */
struct GpuCullPass::Scratch {
  /* A draw to hand to the GPU: a queued object, or one instance of a batch. */
  struct Item {
    glm::vec3 box_min{0.0f};
    glm::vec3 box_max{0.0f};
    const GpuMesh *mesh = nullptr;
    const GpuMaterial *mat = nullptr;
    MeshHandle mesh_handle{};
    rhi::PipelineHandle custom_pipeline{};
    /* Index in the queue, or of the transform in the batch. */
    u32 source = 0u;
    u32 batch = kNone;
    u32 bucket = 0u;
    f32 dist_sq = 0.0f;
    u8 lod_level = 0u;
    u8 variant = 0u;
    bool is_transparent = false;
  };

  /* What the draws of a bucket share. Buckets are drawn in this order. */
  struct BucketKey {
    u64 pipeline = 0u;
    u64 variant = 0u;
    u64 vertex_buffer = 0u;
    u64 index_buffer = 0u;
    auto operator<=>(const BucketKey &) const = default;
  };
  struct BucketKeyHash {
    size_t operator()(const BucketKey &key) const noexcept {
      u64 hash = key.pipeline;
      for (const u64 part : {key.variant, key.vertex_buffer, key.index_buffer})
        hash = base::HashCombine64(hash, part);
      return static_cast<size_t>(hash);
    }
  };

  /* Those of the queue come first, then those of the batches. */
  std::vector<Item> items;
  u32 queue_items = 0u;
  /* Indices of items in draw order. The arrays that go to the GPU follow it. */
  std::vector<u32> order;
  std::vector<GpuDrawBucket> buckets;
  std::vector<GpuCullBucketInfo> bucket_infos;
  /* These three never shrink: only the first order.size(), or object_count, elements count. */
  std::vector<GpuCullCommand> commands;
  std::vector<GpuInstanceData> instances;
  std::vector<GpuObjectData> objects;
  u32 object_count = 0u;

  /* Calls visit(i, out) for every i below count, on several threads when there are many. What it
     appends to out joins the items in the order of i. */
  template <typename Visit> void Collect(u32 count, const Visit &visit) {
    constexpr u32 kGrain = 1024u;
    if (count <= kGrain) {
      for (u32 i = 0u; i < count; ++i)
        visit(i, items);
      return;
    }
    const u32 chunk_count = (count - 1u) / kGrain + 1u;
    if (chunks_.size() < chunk_count)
      chunks_.resize(chunk_count);
    jobsystem::ParallelForRange(count, kGrain, [&](u32 begin, u32 end) {
      std::vector<Item> &out = chunks_[begin / kGrain];
      out.clear();
      for (u32 i = begin; i < end; ++i)
        visit(i, out);
    });
    for (u32 chunk = 0u; chunk < chunk_count; ++chunk)
      items.insert(items.end(), chunks_[chunk].begin(), chunks_[chunk].end());
  }

  /* Puts the items in draw order and groups them into buckets: opaque ones by bucket and roughly
     front to back, then transparent ones strictly back to front with a bucket each. */
  void Arrange() {
    NumberBuckets();
    order.clear();
    transparent_.clear();
    for (u32 i = 0u; i < static_cast<u32>(items.size()); ++i)
      (items[i].is_transparent ? transparent_ : order).push_back(i);
    /* The exponent and three bits of the mantissa: steps of 6% of the distance. */
    SortOrder(1u << 11u, [this](u32 i) { return DistanceBits(items[i]) >> 20u; });
    SortOrder(static_cast<u32>(keys_.size()), [this](u32 i) { return items[i].bucket; });
    std::ranges::sort(transparent_, [this](u32 a, u32 b) {
      const Item &x = items[a];
      const Item &y = items[b];
      return std::tuple(DistanceBits(y), x.bucket, a) < std::tuple(DistanceBits(x), y.bucket, b);
    });
    order.insert(order.end(), transparent_.begin(), transparent_.end());

    buckets.clear();
    const u32 draws = static_cast<u32>(order.size());
    for (u32 begin = 0u; begin < draws;) {
      const Item &first = items[order[begin]];
      const u32 number = first.bucket;
      GpuDrawBucket bucket{
          .mesh = first.mesh_handle,
          .vertex_buffer = first.mesh->vertex_buffer,
          .index_buffer = first.mesh->index_buffer,
          .vertex_buffer_slot = first.mesh->vertex_buffer_slot,
          .custom_pipeline = first.custom_pipeline,
          .pipeline_variant = first.variant,
          .indirect_base = begin,
          .draw_count_index = static_cast<u32>(buckets.size()),
          .index_count = first.mesh->index_count,
          .is_transparent = first.is_transparent,
      };
      u32 end = begin;
      do {
        Item &item = items[order[end]];
        item.bucket = bucket.draw_count_index;
        bucket.total_indices += item.mesh->index_count;
        bucket.sort_dist_sq += item.dist_sq;
        bucket.has_alpha_clip =
            bucket.has_alpha_clip ||
            (item.mat != nullptr && item.mat->blend_mode == gfx::MaterialBlendMode::AlphaClip);
        ++end;
      } while (end < draws && !bucket.is_transparent && !items[order[end]].is_transparent &&
               items[order[end]].bucket == number);
      bucket.max_draws = end - begin;
      bucket.sort_dist_sq /= static_cast<f32>(bucket.max_draws);
      buckets.push_back(bucket);
      begin = end;
    }
  }

  /* Writes the commands, instances and objects of the arranged items. */
  void Fill(const std::vector<RenderObject> &queue, const std::vector<InstancedBatch> &batches) {
    const u32 draws = static_cast<u32>(order.size());
    if (commands.size() < draws) {
      commands.resize(draws);
      instances.resize(draws);
      objects.resize(draws);
    }
    object_count = queue_items;
    batch_objects_.assign(batches.size(), kNone);
    for (u32 i = queue_items; i < draws; ++i) {
      if (u32 &object = batch_objects_[items[i].batch]; object == kNone) {
        object = object_count++;
        objects[object] = BuildGpuObjectData(RenderObject{}, items[i].mat, 0u);
      }
    }
    jobsystem::ParallelForRange(draws, 512u, [&](u32 begin, u32 end) {
      for (u32 draw = begin; draw < end; ++draw) {
        const u32 index = order[draw];
        const Item &item = items[index];
        if (item.batch == kNone) {
          const RenderObject &object = queue[item.source];
          objects[index] = BuildGpuObjectData(object, item.mat, item.lod_level);
          instances[draw] = MakeGpuInstance(object, index);
        } else {
          const InstancedBatch &batch = batches[item.batch];
          const glm::mat4 &model = batch.transforms[item.source];
          instances[draw] = {.model = model,
                             .prev_model = item.source < batch.prev_transforms.size()
                                               ? batch.prev_transforms[item.source]
                                               : model,
                             .object_index = batch_objects_[item.batch]};
        }
        commands[draw] = {.aabb_min = item.box_min,
                          .index_count = item.mesh->index_count,
                          .aabb_max = item.box_max,
                          .first_index = item.mesh->first_index,
                          .vertex_offset = item.mesh->vertex_offset,
                          .first_instance = draw,
                          .padding = item.bucket};
      }
    });
  }

private:
  /* Orders like the distance does, and also defines an order for NaN. */
  [[nodiscard]] static u32 DistanceBits(const Item &item) noexcept {
    return std::bit_cast<u32>(item.dist_sq) & 0x7FFFFFFFu;
  }

  /* Gives every item the rank of its key as bucket. */
  void NumberBuckets() {
    keys_.clear();
    key_numbers_.clear();
    u32 number = 0u;
    for (Item &item : items) {
      const BucketKey key{.pipeline = item.custom_pipeline.Bits(),
                          .variant = item.variant,
                          .vertex_buffer = item.mesh->vertex_buffer.Bits(),
                          .index_buffer = item.mesh->index_buffer.Bits()};
      if (keys_.empty() || keys_[number] != key) {
        const auto [it, added] = key_numbers_.try_emplace(key, static_cast<u32>(keys_.size()));
        if (added)
          keys_.push_back(key);
        number = it->second;
      }
      item.bucket = number;
    }
    order.resize(keys_.size());
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::sort(order, {}, [this](u32 i) -> const BucketKey & { return keys_[i]; });
    offsets_.resize(keys_.size());
    for (u32 rank = 0u; rank < static_cast<u32>(order.size()); ++rank)
      offsets_[order[rank]] = rank;
    for (Item &item : items)
      item.bucket = offsets_[item.bucket];
  }

  /* Stable counting sort of order by key(item index), which is below key_count. */
  template <typename Key> void SortOrder(u32 key_count, const Key &key) {
    offsets_.assign(static_cast<size_t>(key_count) + 1u, 0u);
    for (const u32 i : order)
      ++offsets_[key(i) + 1u];
    std::partial_sum(offsets_.begin(), offsets_.end(), offsets_.begin());
    sorted_.resize(order.size());
    for (const u32 i : order)
      sorted_[offsets_[key(i)]++] = i;
    order.swap(sorted_);
  }

  std::vector<std::vector<Item>> chunks_;
  std::vector<BucketKey> keys_;
  std::unordered_map<BucketKey, u32, BucketKeyHash> key_numbers_;
  std::vector<u32> offsets_;
  std::vector<u32> sorted_;
  std::vector<u32> transparent_;
  /* Index in objects by batch, kNone for a batch without items. */
  std::vector<u32> batch_objects_;
};

GpuCullPass::GpuCullPass() noexcept = default;

GpuCullPass::GpuCullPass(GpuCullPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), shader_(std::move(other.shader_)),
      default_pipeline_(std::move(other.default_pipeline_)),
      custom_pipeline_(std::exchange(other.custom_pipeline_, rhi::PipelineHandle{})),
      commands_ring_(std::move(other.commands_ring_)),
      objects_ring_(std::move(other.objects_ring_)),
      instances_ring_(std::move(other.instances_ring_)),
      buckets_ring_(std::move(other.buckets_ring_)),
      hzb_info_ring_(std::move(other.hzb_info_ring_)),
      indirect_buffers_(std::move(other.indirect_buffers_)),
      indirect_slots_(std::exchange(other.indirect_slots_, {})),
      draw_count_buffers_(std::move(other.draw_count_buffers_)),
      draw_count_slots_(std::exchange(other.draw_count_slots_, {})),
      frame_cursor_(std::exchange(other.frame_cursor_, 0u)),
      max_objects_(std::exchange(other.max_objects_, 0u)),
      max_commands_(std::exchange(other.max_commands_, 0u)),
      last_batch_count_(std::exchange(other.last_batch_count_, 0u)),
      compacted_active_(std::exchange(other.compacted_active_, false)),
      cascade_active_(std::exchange(other.cascade_active_, false)),
      scratch_(std::move(other.scratch_)), graph_commands_(std::move(other.graph_commands_)),
      opaque_buckets_(std::move(other.opaque_buckets_)),
      transparent_buckets_(std::move(other.transparent_buckets_)),
      cascade_buckets_(std::move(other.cascade_buckets_)) {
  other.opaque_buckets_.clear();
  other.transparent_buckets_.clear();
  for (auto &cb : other.cascade_buckets_) {
    cb.clear();
  }
}

GpuCullPass &GpuCullPass::operator=(GpuCullPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    shader_ = std::move(other.shader_);
    default_pipeline_ = std::move(other.default_pipeline_);
    custom_pipeline_ = std::exchange(other.custom_pipeline_, rhi::PipelineHandle{});
    commands_ring_ = std::move(other.commands_ring_);
    objects_ring_ = std::move(other.objects_ring_);
    instances_ring_ = std::move(other.instances_ring_);
    buckets_ring_ = std::move(other.buckets_ring_);
    hzb_info_ring_ = std::move(other.hzb_info_ring_);
    indirect_buffers_ = std::move(other.indirect_buffers_);
    indirect_slots_ = std::exchange(other.indirect_slots_, {});
    draw_count_buffers_ = std::move(other.draw_count_buffers_);
    draw_count_slots_ = std::exchange(other.draw_count_slots_, {});
    frame_cursor_ = std::exchange(other.frame_cursor_, 0u);
    max_objects_ = std::exchange(other.max_objects_, 0u);
    max_commands_ = std::exchange(other.max_commands_, 0u);
    last_batch_count_ = std::exchange(other.last_batch_count_, 0u);
    compacted_active_ = std::exchange(other.compacted_active_, false);
    cascade_active_ = std::exchange(other.cascade_active_, false);
    scratch_ = std::move(other.scratch_);
    graph_commands_ = std::move(other.graph_commands_);
    opaque_buckets_ = std::move(other.opaque_buckets_);
    transparent_buckets_ = std::move(other.transparent_buckets_);
    cascade_buckets_ = std::move(other.cascade_buckets_);
    other.opaque_buckets_.clear();
    other.transparent_buckets_.clear();
    for (auto &cb : other.cascade_buckets_) {
      cb.clear();
    }
  }
  return *this;
}

GpuCullPass::~GpuCullPass() noexcept { Destroy(); }

Result<GpuCullPass> GpuCullPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                        const GpuCullDesc &desc) {
  const std::string_view shader_path = desc.shader_path;
  const u32 max_commands = desc.max_commands;
  if (shader_path.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::Create: shader_path must not be empty",
    });
  }
  if (max_commands == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::Create: max_commands must be greater than zero",
    });
  }

  auto shader_res = gfx::LoadShaderModule(device, &assets, shader_path, rhi::ShaderStage::Compute,
                                          sizeof(GpuCullPush));
  if (!shader_res) {
    return std::unexpected(shader_res.error());
  }

  GpuCullPass pass;
  pass.device_ = &device;
  pass.scratch_ = std::make_unique<Scratch>();
  pass.shader_ = *shader_res;

  rhi::ComputePipelineDesc pipe_desc{};
  pipe_desc.shader = pass.shader_;
  pipe_desc.entry = "computeMain";

  auto pipe_res = device.CreateComputePipeline(pipe_desc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }
  pass.default_pipeline_ = *pipe_res;

  if (auto hzb_res = pass.hzb_info_ring_.Create(device, 1u, "GpuCullHzbInfo"); !hzb_res) {
    return std::unexpected(hzb_res.error());
  }

  if (auto grow_res = pass.EnsureCapacity(device, max_commands); !grow_res) {
    return std::unexpected(grow_res.error());
  }
  return pass;
}

namespace {

/* Zeroes the per-bucket atomic draw counts before a cull dispatch adds to them. */
[[nodiscard]] VoidResult ClearDrawCounts(rhi::CommandEncoder &enc, rhi::BufferHandle counts,
                                         u64 bytes) {
  /* Waits for an earlier cull's writes to, and indirect reads of, this ring buffer. */
  MOSAIC_TRY(enc.Barrier(rhi::BufferBarrier{
      .buffer = counts,
      .before = {rhi::PipelineStage::Compute | rhi::PipelineStage::Indirect,
                 rhi::AccessFlags::ShaderWrite | rhi::AccessFlags::IndirectRead},
      .after = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
      .size = bytes,
  }));
  MOSAIC_TRY(enc.FillBuffer(counts, 0u, bytes, 0u));
  return enc.Barrier(rhi::BufferBarrier{
      .buffer = counts,
      .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
      .after = {rhi::PipelineStage::Compute,
                rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite},
      .size = bytes,
  });
}

} /* namespace */

GpuInstanceData MakeGpuInstance(const RenderObject &object, u32 object_index) noexcept {
  return {.model = object.model,
          .prev_model = object.has_prev_model ? object.prev_model : object.model,
          .object_index = object_index,
          .prev_skinned_vb_slot = object.prev_skinned_vb_slot};
}

VoidResult GpuCullPass::EnsureCapacity(rhi::RhiDevice &device, u32 required_objects, u32 views) {
  const u64 required_draws = static_cast<u64>(required_objects) * views;
  if (required_draws > U32_MAX) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "GpuCullPass: too many objects for one pass"});
  }
  if (required_objects <= max_objects_ && required_draws <= max_commands_ &&
      commands_ring_.IsValid() && objects_ring_.IsValid() && instances_ring_.IsValid() &&
      buckets_ring_.IsValid()) {
    return {};
  }

  const auto grown = [](u32 current, u64 required) {
    if (current == 0u)
      return static_cast<u32>(required);
    u64 capacity = std::max(current, 64u);
    while (capacity < required)
      capacity *= 2u;
    return static_cast<u32>(std::min<u64>(capacity, U32_MAX));
  };
  /* What describes an object is there once; only what the shader writes exists for each view. */
  const u32 new_objects_capacity = grown(max_objects_, required_objects);
  const u32 new_capacity = grown(max_commands_, required_draws);

  gfx::UploadStorageRing<GpuCullCommand, kFramesInFlight> new_ring{};
  if (auto ring_res = new_ring.Create(device, new_objects_capacity, "GpuCullCommandsBuffer");
      !ring_res) {
    return std::unexpected(ring_res.error());
  }

  gfx::UploadStorageRing<GpuObjectData, kFramesInFlight> new_objects{};
  if (auto obj_res = new_objects.Create(device, new_objects_capacity, "GpuCullObjectsBuffer");
      !obj_res) {
    new_ring.Destroy(device);
    return std::unexpected(obj_res.error());
  }

  gfx::UploadStorageRing<GpuInstanceData, kFramesInFlight> new_instances{};
  if (auto inst_res = new_instances.Create(device, new_objects_capacity, "GpuCullInstancesBuffer");
      !inst_res) {
    new_objects.Destroy(device);
    new_ring.Destroy(device);
    return std::unexpected(inst_res.error());
  }

  gfx::UploadStorageRing<GpuCullBucketInfo, kFramesInFlight> new_buckets{};
  if (auto bkt_res = new_buckets.Create(device, new_capacity, "GpuCullBucketsBuffer"); !bkt_res) {
    new_instances.Destroy(device);
    new_objects.Destroy(device);
    new_ring.Destroy(device);
    return std::unexpected(bkt_res.error());
  }

  rhi::BufferDesc ind_desc{};
  ind_desc.size = static_cast<u64>(new_capacity) * sizeof(GpuIndirectDrawCommand);
  ind_desc.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect;
  ind_desc.memory = rhi::MemoryAccess::Device;
  ind_desc.debug_name = "GpuCullIndirectBuffer";

  rhi::BufferDesc cnt_desc{};
  cnt_desc.size = static_cast<u64>(new_capacity) * sizeof(u32);
  cnt_desc.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect |
                   rhi::BufferUsage::TransferSource | rhi::BufferUsage::TransferDestination;
  cnt_desc.memory = rhi::MemoryAccess::Device;
  cnt_desc.debug_name = "GpuCullDrawCountBuffer";

  std::array<gfx::MovableHandle<rhi::BufferHandle>, kFramesInFlight> new_indirects{};
  std::array<u32, kFramesInFlight> new_slots{};
  std::array<gfx::MovableHandle<rhi::BufferHandle>, kFramesInFlight> new_counts{};
  std::array<u32, kFramesInFlight> new_count_slots{};

  auto cleanup_partial = [&](u32 count) {
    for (u32 j = 0u; j < count; ++j) {
      new_indirects[j].Destroy(device);
      new_counts[j].Destroy(device);
    }
    new_buckets.Destroy(device);
    new_instances.Destroy(device);
    new_objects.Destroy(device);
    new_ring.Destroy(device);
  };

  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    auto ind_res = device.CreateBuffer(ind_desc);
    if (!ind_res) {
      cleanup_partial(i);
      return std::unexpected(ind_res.error());
    }
    new_indirects[i] = *ind_res;

    auto ind_slot_res =
        device.GetBindlessIndex(new_indirects[i].Get(), rhi::DescriptorTable::StorageBuffer);
    if (!ind_slot_res) {
      cleanup_partial(i + 1u);
      return std::unexpected(ind_slot_res.error());
    }
    new_slots[i] = *ind_slot_res;

    auto cnt_res = device.CreateBuffer(cnt_desc);
    if (!cnt_res) {
      cleanup_partial(i + 1u);
      return std::unexpected(cnt_res.error());
    }
    new_counts[i] = *cnt_res;

    auto cnt_slot_res =
        device.GetBindlessIndex(new_counts[i].Get(), rhi::DescriptorTable::StorageBuffer);
    if (!cnt_slot_res) {
      cleanup_partial(i + 1u);
      return std::unexpected(cnt_slot_res.error());
    }
    new_count_slots[i] = *cnt_slot_res;
  }

  /* Retire old buffers cleanly via deferred RhiDevice destruction. */
  commands_ring_.Destroy(device);
  objects_ring_.Destroy(device);
  instances_ring_.Destroy(device);
  buckets_ring_.Destroy(device);
  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    indirect_buffers_[i].Destroy(device);
    draw_count_buffers_[i].Destroy(device);
  }

  commands_ring_ = std::move(new_ring);
  objects_ring_ = std::move(new_objects);
  instances_ring_ = std::move(new_instances);
  buckets_ring_ = std::move(new_buckets);
  indirect_buffers_ = std::move(new_indirects);
  indirect_slots_ = new_slots;
  draw_count_buffers_ = std::move(new_counts);
  draw_count_slots_ = new_count_slots;
  max_objects_ = new_objects_capacity;
  max_commands_ = new_capacity;
  frame_cursor_ = 0u;
  return {};
}

void GpuCullPass::Release(rhi::RhiDevice &device) noexcept {
  commands_ring_.Destroy(device);
  objects_ring_.Destroy(device);
  instances_ring_.Destroy(device);
  buckets_ring_.Destroy(device);
  hzb_info_ring_.Destroy(device);
  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    indirect_buffers_[i].Destroy(device);
    indirect_slots_[i] = 0u;
    draw_count_buffers_[i].Destroy(device);
    draw_count_slots_[i] = 0u;
  }
  default_pipeline_.Destroy(device);
  shader_.Destroy(device);
  custom_pipeline_ = rhi::PipelineHandle{};
  frame_cursor_ = 0u;
  max_objects_ = 0u;
  max_commands_ = 0u;
  last_batch_count_ = 0u;
  compacted_active_ = false;
  cascade_active_ = false;
  scratch_.reset();
  opaque_buckets_.clear();
  transparent_buckets_.clear();
  for (auto &cb : cascade_buckets_) {
    cb.clear();
  }
  device_ = nullptr;
}

void GpuCullPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

void GpuCullPass::SetCustomPipeline(rhi::PipelineHandle custom_pipeline) noexcept {
  custom_pipeline_ = custom_pipeline;
}

Result<u32> GpuCullPass::DispatchGpuDriven(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                           const GpuScene &scene, const glm::mat4 &view_proj,
                                           const glm::vec3 &cam_pos, f32 fovy_rad,
                                           const GpuHzbInput &hzb, u32 layer_mask,
                                           bool record_timestamp) {
  if (!IsValid()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::DispatchGpuDriven: pass is not initialized",
    });
  }

  opaque_buckets_.clear();
  transparent_buckets_.clear();
  compacted_active_ = false;

  Scratch &draws = *scratch_;
  const auto &queue = scene.Queue();
  const auto &instanced = scene.InstancedBatches();
  const std::array<glm::vec4, 6> planes = ExtractFrustumPlanesReverseZ(view_proj);
  const std::array<CullView, 1> views{MakeCullView(planes, 0.0f)};
  const bool cpu_cull = !custom_pipeline_;
  const auto add = [&](std::vector<Scratch::Item> &out, Scratch::Item item,
                       const glm::mat4 &model) {
    const auto [box_min, box_max] = TransformAabb(item.mesh->aabb_min, item.mesh->aabb_max, model);
    const glm::vec3 displacement(item.variant == 4u ? std::max(item.mat->displacement_scale, 0.0f)
                                                    : 0.0f);
    item.box_min = box_min - displacement;
    item.box_max = box_max + displacement;
    if (cpu_cull && !IsVisibleInAny(views, item.box_min, item.box_max))
      return;
    const glm::vec3 delta = glm::vec3(model[3]) - cam_pos;
    item.dist_sq = glm::dot(delta, delta);
    out.push_back(item);
  };
  const auto make_item = [&](MeshHandle handle, const GpuMesh *mesh, MaterialHandle material) {
    const GpuMaterial *mat = scene.GetMaterial(material);
    return Scratch::Item{.mesh = mesh,
                         .mat = mat,
                         .mesh_handle = handle,
                         .custom_pipeline = mat ? mat->custom_pipeline : rhi::PipelineHandle{},
                         .variant = SelectPipelineVariant(mat),
                         .is_transparent = IsBlended(mat)};
  };

  draws.items.clear();
  draws.Collect(static_cast<u32>(queue.size()), [&](u32 i, std::vector<Scratch::Item> &out) {
    const RenderObject &obj = queue[i];
    if ((obj.layer_mask & layer_mask) == 0u)
      return;
    u32 lod_level = 0u;
    const MeshHandle handle = SelectLodMesh(obj, scene, cam_pos, fovy_rad, &lod_level);
    const GpuMesh *mesh = DrawableMesh(scene, handle);
    if (mesh == nullptr)
      return;
    Scratch::Item item = make_item(handle, mesh, obj.material);
    item.source = i;
    item.lod_level = static_cast<u8>(lod_level);
    add(out, item, obj.model);
  });
  draws.queue_items = static_cast<u32>(draws.items.size());
  for (u32 b = 0u; b < static_cast<u32>(instanced.size()); ++b) {
    const InstancedBatch &batch = instanced[b];
    const GpuMesh *mesh = DrawableMesh(scene, batch.mesh);
    if ((batch.layer_mask & layer_mask) == 0u || mesh == nullptr)
      continue;
    Scratch::Item shared = make_item(batch.mesh, mesh, batch.material);
    shared.batch = b;
    draws.Collect(static_cast<u32>(batch.transforms.size()),
                  [&](u32 i, std::vector<Scratch::Item> &out) {
                    Scratch::Item item = shared;
                    item.source = i;
                    add(out, item, batch.transforms[i]);
                  });
  }
  if (draws.items.empty()) {
    last_batch_count_ = 0u;
    return 0u;
  }

  draws.Arrange();
  draws.Fill(queue, instanced);
  const u32 total_objects = static_cast<u32>(draws.order.size());
  MOSAIC_TRY(EnsureCapacity(device, total_objects));

  draws.bucket_infos.clear();
  for (const GpuDrawBucket &bucket : draws.buckets) {
    draws.bucket_infos.push_back({bucket.indirect_base, bucket.draw_count_index});
    (bucket.is_transparent ? transparent_buckets_ : opaque_buckets_).push_back(bucket);
  }
  /* Opaque buckets front to back; the transparent ones are in order already. */
  std::sort(opaque_buckets_.begin(), opaque_buckets_.end(),
            [](const GpuDrawBucket &a, const GpuDrawBucket &b) noexcept {
              if (a.custom_pipeline.Bits() != b.custom_pipeline.Bits()) {
                return a.custom_pipeline.Bits() < b.custom_pipeline.Bits();
              }
              if (a.pipeline_variant != b.pipeline_variant) {
                return a.pipeline_variant < b.pipeline_variant;
              }
              return a.sort_dist_sq < b.sort_dist_sq;
            });

  const u32 next = (frame_cursor_ + 1u) % kFramesInFlight;
  const rhi::BufferHandle cmd_buf = commands_ring_.Buffer(next);
  const rhi::BufferHandle obj_buf = objects_ring_.Buffer(next);
  const rhi::BufferHandle inst_buf = instances_ring_.Buffer(next);
  const rhi::BufferHandle bkt_buf = buckets_ring_.Buffer(next);
  const rhi::BufferHandle hzb_buf = hzb_info_ring_.Buffer(next);
  const rhi::BufferHandle ind_buf = indirect_buffers_[next].Get();
  const rhi::BufferHandle cnt_buf = draw_count_buffers_[next].Get();

  const u32 cmd_slot = commands_ring_.BindlessSlot(next);
  const u32 bkt_slot = buckets_ring_.BindlessSlot(next);
  const u32 hzb_info_slot = hzb_info_ring_.BindlessSlot(next);
  const u32 ind_slot = indirect_slots_[next];
  const u32 cnt_slot = draw_count_slots_[next];

  if (auto r =
          commands_ring_.WriteSlot(device, next, std::span(draws.commands).first(total_objects));
      !r) {
    return std::unexpected(r.error());
  }
  if (auto r =
          objects_ring_.WriteSlot(device, next, std::span(draws.objects).first(draws.object_count));
      !r) {
    return std::unexpected(r.error());
  }
  if (auto r =
          instances_ring_.WriteSlot(device, next, std::span(draws.instances).first(total_objects));
      !r) {
    return std::unexpected(r.error());
  }
  if (auto r = buckets_ring_.WriteSlot(device, next, draws.bucket_infos); !r) {
    return std::unexpected(r.error());
  }

  GpuHzbCullInfo hzb_info{};
  hzb_info.view_proj = hzb.prev_view_proj;
  hzb_info.hzb_base_size = hzb.base_size;
  hzb_info.mip_count = hzb.valid ? std::min(hzb.mip_count, kMaxHzbPyramidMips) : 0u;
  hzb_info.buckets_slot = bkt_slot;
  hzb_info.mip_slots = hzb.mip_slots;
  if (auto r =
          hzb_info_ring_.WriteSlot(device, next, std::span<const GpuHzbCullInfo, 1>{&hzb_info, 1u});
      !r) {
    return std::unexpected(r.error());
  }

  gfx::ScopedGpuTimestamp cull_ts(enc, "GpuCullPass", record_timestamp);

  (void)enc.UseResource(cmd_buf);
  (void)enc.UseResource(obj_buf);
  (void)enc.UseResource(inst_buf);
  (void)enc.UseResource(bkt_buf);
  (void)enc.UseResource(hzb_buf);
  (void)enc.UseResource(ind_buf);
  (void)enc.UseResource(cnt_buf);

  MOSAIC_TRY(ClearDrawCounts(enc, cnt_buf, draws.bucket_infos.size() * sizeof(u32)));

  if (auto bind_res = enc.BindPipeline(Pipeline()); !bind_res) {
    return std::unexpected(bind_res.error());
  }

  const bool use_hzb = hzb.valid && hzb.mip_count > 0u && hzb.sampler_slot != 0u;
  GpuCullPush push{};
  push.planes = planes;
  push.commands_slot = cmd_slot;
  push.draws_slot = ind_slot;
  push.batch_count = total_objects;
  /* bit 0: use_hzb, bit 1: compact_enabled (1), bits 16..31: draw_count_slot. */
  push.use_hzb = (use_hzb ? 1u : 0u) | 2u | ((cnt_slot & 0xFFFFu) << 16u);
  /* low 16 bits: hzb_sampler_slot, high 16 bits: hzb_info_slot. */
  push.hzb_sampler_slot = (hzb.sampler_slot & 0xFFFFu) | ((hzb_info_slot & 0xFFFFu) << 16u);
  push.frame_slot = 0u;

  if (auto pc_res = gfx::PushConstants(enc, push); !pc_res) {
    return std::unexpected(pc_res.error());
  }

  const u32 groups_x = (total_objects + 63u) / 64u;
  if (auto disp_res = enc.Dispatch(groups_x, 1u, 1u); !disp_res) {
    return std::unexpected(disp_res.error());
  }

  const std::array<rhi::BufferBarrier, 2> post_bars = {
      rhi::BufferBarrier{
          .buffer = ind_buf,
          .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
          .after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead},
          .offset = 0u,
          .size = rhi::WholeSize,
      },
      rhi::BufferBarrier{
          .buffer = cnt_buf,
          .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
          .after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead},
          .offset = 0u,
          .size = rhi::WholeSize,
      },
  };
  rhi::Barriers barriers{};
  barriers.buffers = post_bars;
  if (auto bar_res = enc.Barrier(barriers); !bar_res) {
    return std::unexpected(bar_res.error());
  }

  frame_cursor_ = next;
  last_batch_count_ = total_objects;
  compacted_active_ = true;
  cascade_active_ = false;
  return total_objects;
}

Result<u32> GpuCullPass::DispatchShadowCascades(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                                const GpuScene &scene,
                                                const CascadeShadowData &cascades, u32 layer_mask,
                                                bool record_timestamp) {
  if (!IsValid()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::DispatchShadowCascades: pass is not initialized",
    });
  }

  for (auto &cb : cascade_buckets_) {
    cb.clear();
  }
  cascade_active_ = false;

  Scratch &draws = *scratch_;
  const auto &queue = scene.Queue();
  const auto &instanced = scene.InstancedBatches();

  constexpr std::array<f32, 4> kCascadeScale{1.5f, 2.5f, 4.5f, 7.0f};
  std::array<GpuCullPush, 4> pushes{};
  std::array<CullView, 4> views{};
  for (u32 c = 0u; c < 4u; ++c) {
    const u32 min_radius_mm =
        std::min(static_cast<u32>(
                     std::max(cascades.texel_sizes[c], 0.0f) * kCascadeScale[c] * 1000.0f + 0.5f),
                 65535u);
    pushes[c].planes = ExtractFrustumPlanesReverseZ(cascades.light_vp[c]);
    pushes[c].hzb_sampler_slot = min_radius_mm;
    views[c] = MakeCullView(pushes[c].planes, static_cast<f32>(min_radius_mm) * 0.002f);
  }

  constexpr glm::vec3 kCascadeCullEpsilon{0.05f, 0.05f, 0.05f};
  const f32 min_c0_radius = cascades.texel_sizes[0] * 1.5f;
  const bool cpu_cull = !custom_pipeline_;
  const auto add = [&](std::vector<Scratch::Item> &out, Scratch::Item item,
                       const glm::mat4 &model) {
    if (HasValidLocalAabb(item.mesh->aabb_min, item.mesh->aabb_max)) {
      const auto [box_min, box_max] =
          TransformAabb(item.mesh->aabb_min, item.mesh->aabb_max, model);
      if (0.5f * glm::length(box_max - box_min) < min_c0_radius)
        return;
      item.box_min = box_min - kCascadeCullEpsilon;
      item.box_max = box_max + kCascadeCullEpsilon;
    } else {
      item.box_min = glm::vec3(model[3]) - glm::vec3{1e4f};
      item.box_max = glm::vec3(model[3]) + glm::vec3{1e4f};
    }
    if (!cpu_cull || IsVisibleInAny(views, item.box_min, item.box_max))
      out.push_back(item);
  };

  draws.items.clear();
  draws.Collect(static_cast<u32>(queue.size()), [&](u32 i, std::vector<Scratch::Item> &out) {
    const RenderObject &obj = queue[i];
    if (!obj.casts_shadow || (obj.layer_mask & layer_mask) == 0u)
      return;
    const MeshHandle handle = SelectLodMesh(obj, scene, cascades.camera_pos, cascades.fovy_rad);
    const GpuMesh *mesh = DrawableMesh(scene, handle);
    const GpuMaterial *mat = scene.GetMaterial(obj.material);
    if (mesh == nullptr || IsBlended(mat))
      return;
    add(out,
        {.mesh = mesh,
         .mat = mat,
         .mesh_handle = handle,
         .source = i,
         .variant = SelectShadowVariant(mat)},
        obj.model);
  });
  draws.queue_items = static_cast<u32>(draws.items.size());
  for (u32 b = 0u; b < static_cast<u32>(instanced.size()); ++b) {
    const InstancedBatch &batch = instanced[b];
    const GpuMesh *mesh = DrawableMesh(scene, batch.mesh);
    const GpuMaterial *mat = scene.GetMaterial(batch.material);
    if (!batch.casts_shadow || (batch.layer_mask & layer_mask) == 0u || mesh == nullptr ||
        IsBlended(mat))
      continue;
    draws.Collect(static_cast<u32>(batch.transforms.size()),
                  [&](u32 i, std::vector<Scratch::Item> &out) {
                    add(out,
                        {.mesh = mesh,
                         .mat = mat,
                         .mesh_handle = batch.mesh,
                         .source = i,
                         .batch = b,
                         .variant = SelectShadowVariant(mat)},
                        batch.transforms[i]);
                  });
  }
  if (draws.items.empty()) {
    last_batch_count_ = 0u;
    return 0u;
  }

  draws.Arrange();
  draws.Fill(queue, instanced);
  const u32 total_objects = static_cast<u32>(draws.order.size());
  MOSAIC_TRY(EnsureCapacity(device, total_objects, 4u));

  const u32 num_buckets = static_cast<u32>(draws.buckets.size());
  draws.bucket_infos.clear();
  for (u32 c = 0u; c < 4u; ++c) {
    for (GpuDrawBucket bucket : draws.buckets) {
      bucket.indirect_base += c * total_objects;
      bucket.draw_count_index += c * num_buckets;
      draws.bucket_infos.push_back({bucket.indirect_base, bucket.draw_count_index});
      cascade_buckets_[c].push_back(bucket);
    }
  }

  const u32 next = (frame_cursor_ + 1u) % kFramesInFlight;
  const rhi::BufferHandle cmd_buf = commands_ring_.Buffer(next);
  const rhi::BufferHandle obj_buf = objects_ring_.Buffer(next);
  const rhi::BufferHandle inst_buf = instances_ring_.Buffer(next);
  const rhi::BufferHandle bkt_buf = buckets_ring_.Buffer(next);
  const rhi::BufferHandle hzb_buf = hzb_info_ring_.Buffer(next);
  const rhi::BufferHandle ind_buf = indirect_buffers_[next].Get();
  const rhi::BufferHandle cnt_buf = draw_count_buffers_[next].Get();

  if (auto r =
          commands_ring_.WriteSlot(device, next, std::span(draws.commands).first(total_objects));
      !r) {
    return std::unexpected(r.error());
  }
  if (auto r =
          objects_ring_.WriteSlot(device, next, std::span(draws.objects).first(draws.object_count));
      !r) {
    return std::unexpected(r.error());
  }
  if (auto r =
          instances_ring_.WriteSlot(device, next, std::span(draws.instances).first(total_objects));
      !r) {
    return std::unexpected(r.error());
  }
  if (auto r = buckets_ring_.WriteSlot(device, next, draws.bucket_infos); !r) {
    return std::unexpected(r.error());
  }

  GpuHzbCullInfo hzb_info{};
  hzb_info.buckets_slot = buckets_ring_.BindlessSlot(next);
  if (auto r =
          hzb_info_ring_.WriteSlot(device, next, std::span<const GpuHzbCullInfo, 1>{&hzb_info, 1u});
      !r) {
    return std::unexpected(r.error());
  }

  gfx::ScopedGpuTimestamp cull_ts(enc, "ShadowCsmCull", record_timestamp);

  (void)enc.UseResource(cmd_buf);
  (void)enc.UseResource(obj_buf);
  (void)enc.UseResource(inst_buf);
  (void)enc.UseResource(bkt_buf);
  (void)enc.UseResource(hzb_buf);
  (void)enc.UseResource(ind_buf);
  (void)enc.UseResource(cnt_buf);

  MOSAIC_TRY(ClearDrawCounts(enc, cnt_buf, draws.bucket_infos.size() * sizeof(u32)));
  if (auto bind_res = enc.BindPipeline(Pipeline()); !bind_res) {
    return std::unexpected(bind_res.error());
  }

  const u32 groups_x = (total_objects + 63u) / 64u;
  const u32 hzb_info_hi = (hzb_info_ring_.BindlessSlot(next) & 0xFFFFu) << 16u;
  for (u32 c = 0u; c < 4u; ++c) {
    GpuCullPush &push = pushes[c];
    push.commands_slot = commands_ring_.BindlessSlot(next);
    push.draws_slot = indirect_slots_[next];
    push.batch_count = total_objects;
    push.use_hzb = 2u | ((draw_count_slots_[next] & 0xFFFFu) << 16u);
    push.hzb_sampler_slot |= hzb_info_hi;
    push.frame_slot = c * num_buckets;
    if (auto pc_res = gfx::PushConstants(enc, push); !pc_res) {
      return std::unexpected(pc_res.error());
    }
    if (auto disp_res = enc.Dispatch(groups_x, 1u, 1u); !disp_res) {
      return std::unexpected(disp_res.error());
    }
  }

  const std::array<rhi::BufferBarrier, 2> post_bars = {
      rhi::BufferBarrier{
          .buffer = ind_buf,
          .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
          .after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead},
          .offset = 0u,
          .size = rhi::WholeSize,
      },
      rhi::BufferBarrier{
          .buffer = cnt_buf,
          .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
          .after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead},
          .offset = 0u,
          .size = rhi::WholeSize,
      },
  };
  rhi::Barriers barriers{};
  barriers.buffers = post_bars;
  if (auto bar_res = enc.Barrier(barriers); !bar_res) {
    return std::unexpected(bar_res.error());
  }

  frame_cursor_ = next;
  last_batch_count_ = total_objects * 4u;
  compacted_active_ = false;
  cascade_active_ = true;
  return total_objects * 4u;
}

VoidResult GpuCullPass::DispatchCommands(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                         std::span<const GpuCullCommand> commands,
                                         const glm::mat4 &view_proj, bool record_timestamp) {
  if (!IsValid()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::DispatchCommands: pass is not initialized",
    });
  }

  if (commands.empty()) {
    last_batch_count_ = 0u;
    compacted_active_ = false;
    return {};
  }

  const u32 batch_count = static_cast<u32>(commands.size());
  if (auto grow_res = EnsureCapacity(device, batch_count); !grow_res) {
    return std::unexpected(grow_res.error());
  }

  const u32 next = (frame_cursor_ + 1u) % kFramesInFlight;
  const rhi::BufferHandle cmd_buf = commands_ring_.Buffer(next);
  const rhi::BufferHandle ind_buf = indirect_buffers_[next].Get();
  const u32 cmd_slot = commands_ring_.BindlessSlot(next);
  const u32 ind_slot = indirect_slots_[next];

  if (auto write_res = commands_ring_.WriteSlot(device, next, commands.first(batch_count));
      !write_res) {
    return std::unexpected(write_res.error());
  }

  gfx::ScopedGpuTimestamp cull_ts(enc, "GpuCullPass", record_timestamp);

  if (auto use_res = enc.UseResource(cmd_buf); !use_res) {
    return std::unexpected(use_res.error());
  }
  if (auto use_res = enc.UseResource(ind_buf); !use_res) {
    return std::unexpected(use_res.error());
  }

  if (auto bind_res = enc.BindPipeline(Pipeline()); !bind_res) {
    return std::unexpected(bind_res.error());
  }

  GpuCullPush push{};
  push.planes = ExtractFrustumPlanesReverseZ(view_proj);
  push.commands_slot = cmd_slot;
  push.draws_slot = ind_slot;
  push.batch_count = batch_count;
  push.use_hzb = 0u;
  push.hzb_sampler_slot = 0u;
  push.frame_slot = 0u;

  if (auto pc_res = gfx::PushConstants(enc, push); !pc_res) {
    return std::unexpected(pc_res.error());
  }

  const u32 groups_x = (batch_count + 63u) / 64u;
  if (auto disp_res = enc.Dispatch(groups_x, 1u, 1u); !disp_res) {
    return std::unexpected(disp_res.error());
  }

  rhi::BufferBarrier barrier{};
  barrier.buffer = ind_buf;
  barrier.before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite};
  barrier.after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead};
  barrier.offset = 0u;
  barrier.size = rhi::WholeSize;

  rhi::Barriers barriers{};
  barriers.buffers = std::span<const rhi::BufferBarrier, 1>{&barrier, 1u};
  if (auto bar_res = enc.Barrier(barriers); !bar_res) {
    return std::unexpected(bar_res.error());
  }
  frame_cursor_ = next;
  last_batch_count_ = batch_count;
  compacted_active_ = false;
  return {};
}

VoidResult GpuCullPass::Reserve(const GpuScene &scene, u32 views) {
  std::size_t objects = scene.Queue().size();
  for (const InstancedBatch &batch : scene.InstancedBatches()) {
    objects += batch.transforms.size();
  }
  return EnsureCapacity(*device_, static_cast<u32>(std::min<std::size_t>(objects, U32_MAX)), views);
}

gfx::GraphHandle GpuCullPass::AddToGraph(gfx::FrameBuilder &frame, const GpuCullInput &input) {
  if (frame.IsSkipped() || !IsValid()) {
    return {};
  }
  if (input.scene == nullptr) {
    /* Grow now: the indirect buffer imported below must be the one the dispatch writes. */
    if (auto r = EnsureCapacity(*device_, static_cast<u32>(input.commands.size())); !r) {
      frame.Fail(r.error());
      return {};
    }
    graph_commands_.assign(input.commands.begin(), input.commands.end());
  } else {
    if (auto r = Reserve(*input.scene, 1u); !r) {
      frame.Fail(r.error());
      return {};
    }
  }
  const u64 indirect_bytes =
      static_cast<u64>(max_commands_) * static_cast<u64>(sizeof(GpuIndirectDrawCommand));
  const gfx::GraphHandle indirect_res = frame.ImportBuffer(
      "GpuCullIndirectBuffers", NextIndirectBuffer(), indirect_bytes, true, false);
  gfx::PassBuilder pass = frame.AddPass("GpuCull", rhi::QueueType::Graphics);
  for (const gfx::GraphHandle r : input.reads) {
    if (r.IsValid()) {
      pass.ReadBuffer(r, rhi::PipelineStage::Compute);
    }
  }
  pass.WriteBuffer(indirect_res, rhi::PipelineStage::Compute)
      .Execute([this, scene = input.scene, view_proj = input.view_proj, cam_pos = input.camera_pos,
                fovy_rad = input.fovy_rad, hzb = input.hzb, layer_mask = input.layer_mask,
                out_submitted = input.out_submitted](gfx::RenderPassCtx &ctx) -> VoidResult {
        u32 submitted = 0u;
        if (scene != nullptr) {
          auto res = DispatchGpuDriven(ctx.device, ctx.encoder, *scene, view_proj, cam_pos,
                                       fovy_rad, hzb, layer_mask, ctx.gpu_profiler_enabled);
          if (!res) {
            return std::unexpected(res.error());
          }
          submitted = *res;
        } else {
          if (auto res = DispatchCommands(ctx.device, ctx.encoder, graph_commands_, view_proj,
                                          ctx.gpu_profiler_enabled);
              !res) {
            return res;
          }
          submitted = last_batch_count_;
        }
        if (out_submitted != nullptr) {
          *out_submitted = submitted;
        }
        return {};
      });
  return indirect_res;
}

} /* namespace mosaic::gfx_3d */
