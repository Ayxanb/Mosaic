#include <mosaic/gfx/frame_graph.hpp>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <queue>
#include <unordered_map>
#include <vector>

#include "gfx_log.hpp"

namespace mosaic::gfx {

namespace {

const char *QueueTag(rhi::QueueType q) noexcept {
  switch (q) {
  case rhi::QueueType::Graphics:
    return "Gfx";
  case rhi::QueueType::Compute:
    return "AsyncCompute";
  case rhi::QueueType::Transfer:
    return "Transfer";
  }
  return "Gfx";
}

bool IsWriteAccess(rhi::AccessFlags access) noexcept {
  const u64 bits = static_cast<u64>(access);
  const u64 write_mask = static_cast<u64>(rhi::AccessFlags::ShaderWrite) |
                         static_cast<u64>(rhi::AccessFlags::ColorWrite) |
                         static_cast<u64>(rhi::AccessFlags::DepthStencilWrite) |
                         static_cast<u64>(rhi::AccessFlags::TransferWrite);
  return (bits & write_mask) != 0ull;
}

rhi::PipelineStage DerivePipelineStage(rhi::QueueType queue, rhi::AccessFlags access,
                                       rhi::ImageLayout layout,
                                       rhi::PipelineStage explicit_stage) noexcept {
  if (explicit_stage != rhi::PipelineStage::None) {
    return explicit_stage;
  }
  using rhi::AccessFlags;
  using rhi::ImageLayout;
  using rhi::PipelineStage;
  using rhi::QueueType;

  if (queue == QueueType::Transfer || access == AccessFlags::TransferRead ||
      access == AccessFlags::TransferWrite || layout == ImageLayout::TransferSource ||
      layout == ImageLayout::TransferDestination) {
    return PipelineStage::Transfer;
  }
  if (queue == QueueType::Compute) {
    return PipelineStage::Compute;
  }
  if (access == AccessFlags::ColorWrite || layout == ImageLayout::ColorAttachment) {
    return PipelineStage::ColorOutput;
  }
  if (access == AccessFlags::DepthStencilWrite || layout == ImageLayout::DepthStencilAttachment) {
    return PipelineStage::DepthStencil;
  }
  if (layout == ImageLayout::Present) {
    return PipelineStage::None;
  }
  if (access == AccessFlags::ShaderRead || access == AccessFlags::ShaderWrite) {
    return PipelineStage::FragmentShader;
  }
  return PipelineStage::AllCommands;
}

/* Extracts a deterministic named cycle path via 3-color DFS when Kahn topo-sort
 * fails. */
std::string ExtractCyclePath(const std::vector<GraphPassDesc> &passes,
                             const std::vector<std::vector<u32>> &adj) {
  const u32 n = static_cast<u32>(passes.size());
  /* 0 = unvisited, 1 = on recursion stack, 2 = completely explored */
  std::vector<u8> color(n, 0u);
  std::vector<u32> stack;
  std::vector<u32> cycle;

  auto dfs = [&](auto &&self, u32 u) -> bool {
    color[u] = 1u;
    stack.push_back(u);
    for (u32 v : adj[u]) {
      if (color[v] == 1u) {
        auto it = std::find(stack.begin(), stack.end(), v);
        if (it != stack.end()) {
          cycle.assign(it, stack.end());
          cycle.push_back(v);
        }
        return true;
      }
      if (color[v] == 0u && self(self, v)) {
        return true;
      }
    }
    stack.pop_back();
    color[u] = 2u;
    return false;
  };

  for (u32 u = 0; u < n; ++u) {
    if (color[u] == 0u && dfs(dfs, u)) {
      break;
    }
  }

  std::string msg = "FrameGraph cycle detected: ";
  for (size_t i = 0; i < cycle.size(); ++i) {
    if (i > 0u) {
      msg += " -> ";
    }
    msg += passes[cycle[i]].name;
  }
  return msg;
}

} /* namespace */

u32 FrameGraph::AddResource(GraphResourceDesc desc) {
  const u32 id = static_cast<u32>(resources_.size());
  resources_.push_back(std::move(desc));
  compiled_ok_ = false;
  return id;
}

VoidResult FrameGraph::AddPass(GraphPassDesc desc) {
  if (desc.name.empty()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "FrameGraph pass name cannot be empty"});
  }
  for (const auto &p : passes_) {
    if (p.name == desc.name) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Duplicate FrameGraph pass name: " + desc.name});
    }
  }
  for (const auto &att : desc.attachments) {
    const auto write_it =
        std::ranges::find(desc.writes, att.resource_id, &ResourceUsage::resource_id);
    const auto read_it =
        std::ranges::find(desc.reads, att.resource_id, &ResourceUsage::resource_id);

    const bool is_read_only_depth =
        (att.layout == rhi::ImageLayout::ShaderReadOnly ||
         att.layout == rhi::ImageLayout::DepthStencilReadOnly) ||
        (att.layout == rhi::ImageLayout::DepthStencilAttachment &&
         att.load_op == rhi::LoadOp::LOAD && att.store_op == rhi::StoreOp::DONT_CARE) ||
        (write_it == desc.writes.end() && read_it != desc.reads.end() &&
         att.layout == rhi::ImageLayout::DepthStencilAttachment);

    if (is_read_only_depth) {
      if (write_it != desc.writes.end()) {
        if (write_it->layout != att.layout) {
          return std::unexpected(
              Error{ErrorCategory::InvalidArgument, "Conflicting attachment layouts"});
        }
      } else if (read_it == desc.reads.end()) {
        const rhi::PipelineStage depth_read_stage =
            (att.layout == rhi::ImageLayout::DepthStencilAttachment)
                ? rhi::PipelineStage::DepthStencil
                : rhi::PipelineStage::None;
        desc.reads.push_back(
            {att.resource_id, rhi::AccessFlags::ShaderRead, att.layout, depth_read_stage});
      } else if (read_it->layout != att.layout) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument, "Conflicting attachment layouts"});
      }
      continue;
    }

    if (write_it == desc.writes.end()) {
      desc.writes.push_back({att.resource_id,
                             att.layout == rhi::ImageLayout::DepthStencilAttachment
                                 ? rhi::AccessFlags::DepthStencilWrite
                                 : rhi::AccessFlags::ColorWrite,
                             att.layout});
    } else if (write_it->layout != att.layout) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Conflicting attachment layouts"});
    }
  }
  passes_.push_back(std::move(desc));
  compiled_ok_ = false;
  return {};
}

void FrameGraph::ClearCompiledRetainingCapacity() noexcept {
  compiled_.executed_pass_indices.clear();
  compiled_.culled_pass_indices.clear();
  compiled_.texture_barriers.clear();
  compiled_.buffer_barriers.clear();
  for (auto &bucket : compiled_.per_pass_barriers) {
    bucket.texture_barriers.clear();
    bucket.buffer_barriers.clear();
  }
  compiled_.resource_lifetimes.clear();
  compiled_.alias_slot_count = 0u;
}

VoidResult FrameGraph::Compile() {
  ClearCompiledRetainingCapacity();
  compiled_ok_ = false;
  scratch_.states.clear();

  const u32 n = static_cast<u32>(passes_.size());
  if (n == 0u) {
    compiled_ok_ = true;
    return {};
  }

  const u32 res_count = static_cast<u32>(resources_.size());

  auto reset_nested = [](std::vector<std::vector<u32>> &vec, u32 count) {
    if (vec.size() < count) {
      vec.resize(count);
    }
    for (u32 i = 0u; i < count; ++i) {
      vec[i].clear();
    }
  };

  /* Step 1: Validate pass references and collect per-resource writers/readers
   * into persistent scratch containers (zero per-frame heap allocations after
   * warm-up). */
  auto &name_to_idx = scratch_.name_to_idx;
  name_to_idx.clear();
  if (name_to_idx.bucket_count() < n) {
    name_to_idx.reserve(n);
  }
  for (u32 i = 0; i < n; ++i) {
    name_to_idx.emplace(passes_[i].name, i);
  }

  auto &writers = scratch_.writers;
  auto &readers = scratch_.readers;
  reset_nested(writers, res_count);
  reset_nested(readers, res_count);

  for (u32 i = 0; i < n; ++i) {
    for (const auto &r : passes_[i].reads) {
      if (r.resource_id >= res_count) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "FrameGraph read references invalid resource id"});
      }
      readers[r.resource_id].push_back(i);
    }
    for (const auto &w : passes_[i].writes) {
      if (w.resource_id >= res_count) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "FrameGraph write references invalid resource id"});
      }
      writers[w.resource_id].push_back(i);
    }
    for (const auto &att : passes_[i].attachments) {
      if (att.resource_id >= res_count) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "FrameGraph attachment references invalid resource id"});
      }
    }
    for (const auto &dep_name : passes_[i].after_passes) {
      if (name_to_idx.find(dep_name) == name_to_idx.end()) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "FrameGraph after_passes references unknown pass: " + dep_name});
      }
    }
  }

  /* Step 2: Build directed dependency DAG (explicit after_passes + SSA
   * multi-writer + producer->consumer). */
  auto &adj = scratch_.adj;
  auto &rev_adj = scratch_.rev_adj;
  reset_nested(adj, n);
  reset_nested(rev_adj, n);

  auto add_edge = [&](u32 from, u32 to) {
    auto &out = adj[from];
    if (std::find(out.begin(), out.end(), to) == out.end()) {
      out.push_back(to);
      rev_adj[to].push_back(from);
    }
  };

  for (u32 i = 0; i < n; ++i) {
    for (const auto &dep_name : passes_[i].after_passes) {
      const auto it = name_to_idx.find(dep_name);
      if (it == name_to_idx.end()) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "FrameGraph after_passes references unknown pass: " + dep_name});
      }
      add_edge(it->second, i);
    }
  }

  auto &uniq_writers = scratch_.uniq_writers;
  for (u32 r = 0; r < res_count; ++r) {
    auto &w_list = writers[r];
    /* Deduplicate writer indices while preserving registration order. */
    uniq_writers.clear();
    if (uniq_writers.capacity() < w_list.size()) {
      uniq_writers.reserve(w_list.size());
    }
    for (u32 w : w_list) {
      if (std::find(uniq_writers.begin(), uniq_writers.end(), w) == uniq_writers.end()) {
        uniq_writers.push_back(w);
      }
    }

    /* Chain multi-writers in registration order (e.g. GBuffer -> Decals ->
     * Lighting). */
    for (size_t k = 1; k < uniq_writers.size(); ++k) {
      add_edge(uniq_writers[k - 1], uniq_writers[k]);
    }

    /* A reader consumes the most recent version and precedes its replacement.
       A transient forward reference depends on the first producer. */
    for (u32 reader : readers[r]) {
      auto next = std::lower_bound(uniq_writers.begin(), uniq_writers.end(), reader);
      if (next != uniq_writers.end() && *next == reader)
        continue;
      if (next != uniq_writers.begin())
        add_edge(*std::prev(next), reader);
      else if (!resources_[r].is_external && next != uniq_writers.end()) {
        add_edge(*next, reader);
        ++next;
      }
      if (next != uniq_writers.end())
        add_edge(reader, *next);
    }
  }

  /* Sort adjacency lists for deterministic traversal and cycle extraction. */
  for (u32 u = 0; u < n; ++u) {
    std::sort(adj[u].begin(), adj[u].end());
    std::sort(rev_adj[u].begin(), rev_adj[u].end());
  }

  /* Step 3: Kahn topological sort with min-heap tie-breaking by registration
   * index using persistent scratch heap vector. */
  auto &indegree = scratch_.indegree;
  indegree.assign(n, 0u);
  for (u32 u = 0; u < n; ++u) {
    for (u32 v : adj[u]) {
      ++indegree[v];
    }
  }

  auto &ready_heap = scratch_.ready_heap;
  ready_heap.clear();
  for (u32 u = 0; u < n; ++u) {
    if (indegree[u] == 0u) {
      ready_heap.push_back(u);
      std::push_heap(ready_heap.begin(), ready_heap.end(), std::greater<u32>{});
    }
  }

  auto &topo_order = scratch_.topo_order;
  topo_order.clear();
  if (topo_order.capacity() < n) {
    topo_order.reserve(n);
  }
  while (!ready_heap.empty()) {
    std::pop_heap(ready_heap.begin(), ready_heap.end(), std::greater<u32>{});
    const u32 u = ready_heap.back();
    ready_heap.pop_back();
    topo_order.push_back(u);
    for (u32 v : adj[u]) {
      if (--indegree[v] == 0u) {
        ready_heap.push_back(v);
        std::push_heap(ready_heap.begin(), ready_heap.end(), std::greater<u32>{});
      }
    }
  }

  if (topo_order.size() != n) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, ExtractCyclePath(passes_, adj)});
  }

  /* Step 4: Backwards dead-pass culling over the actual DAG edges. */
  auto &alive = scratch_.alive;
  alive.assign(n, 0u);
  auto &worklist = scratch_.worklist;
  worklist.clear();
  for (u32 i = 0; i < n; ++i) {
    bool is_root = passes_[i].side_effect;
    if (!is_root) {
      for (const auto &w : passes_[i].writes) {
        if (resources_[w.resource_id].is_external) {
          is_root = true;
          break;
        }
      }
    }
    if (is_root) {
      alive[i] = 1u;
      worklist.push_back(i);
    }
  }

  while (!worklist.empty()) {
    const u32 cur = worklist.back();
    worklist.pop_back();
    for (u32 pred : rev_adj[cur]) {
      if (alive[pred] == 0u) {
        alive[pred] = 1u;
        worklist.push_back(pred);
      }
    }
  }

  for (u32 idx : topo_order) {
    if (alive[idx] != 0u) {
      compiled_.executed_pass_indices.push_back(idx);
    }
  }
  for (u32 i = 0; i < n; ++i) {
    if (alive[i] == 0u) {
      compiled_.culled_pass_indices.push_back(i);
    }
  }

  /* Step 5: Compute transient resource lifetimes and assign greedy
   * interval-coloring alias slots partitioned by compatible kind, format,
   * dimensions, usage and samples, with best-fit >= buffer aliasing. */
  const u32 exec_count = static_cast<u32>(compiled_.executed_pass_indices.size());
  auto &first_use = scratch_.first_use;
  auto &last_use = scratch_.last_use;
  first_use.assign(res_count, U32_MAX);
  last_use.assign(res_count, 0u);

  auto touch_resource = [&](u32 res_id, u32 exec_order) {
    if (resources_[res_id].is_external) {
      return;
    }
    if (first_use[res_id] == U32_MAX) {
      first_use[res_id] = exec_order;
    }
    if (exec_order > last_use[res_id]) {
      last_use[res_id] = exec_order;
    }
  };

  for (u32 exec_i = 0; exec_i < exec_count; ++exec_i) {
    const u32 pass_idx = compiled_.executed_pass_indices[exec_i];
    const auto &p = passes_[pass_idx];
    for (const auto &r : p.reads) {
      touch_resource(r.resource_id, exec_i);
    }
    for (const auto &w : p.writes) {
      touch_resource(w.resource_id, exec_i);
    }
    for (const auto &att : p.attachments) {
      touch_resource(att.resource_id, exec_i);
    }
  }

  auto &lifetimes = scratch_.lifetimes;
  lifetimes.clear();
  for (u32 r = 0; r < res_count; ++r) {
    if (first_use[r] != U32_MAX) {
      lifetimes.push_back(ResourceLifetime{
          .resource_id = r,
          .first_exec_order = first_use[r],
          .last_exec_order = last_use[r],
          .alias_slot = 0u,
      });
    }
  }

  std::sort(lifetimes.begin(), lifetimes.end(),
            [&](const ResourceLifetime &a, const ResourceLifetime &b) {
              if (a.first_exec_order != b.first_exec_order) {
                return a.first_exec_order < b.first_exec_order;
              }
              const auto &ra = resources_[a.resource_id];
              const auto &rb = resources_[b.resource_id];
              if (ra.kind == rhi::ResourceKind::Buffer && rb.kind == rhi::ResourceKind::Buffer &&
                  ra.buffer_bytes != rb.buffer_bytes) {
                return ra.buffer_bytes > rb.buffer_bytes;
              }
              if (a.last_exec_order != b.last_exec_order) {
                return a.last_exec_order < b.last_exec_order;
              }
              return a.resource_id < b.resource_id;
            });

  auto &alias_slots = scratch_.alias_slots;
  alias_slots.clear();
  auto &alias_predecessor = scratch_.alias_predecessor;
  alias_predecessor.assign(res_count, U32_MAX);
  auto &aliased = scratch_.aliased;
  aliased.assign(res_count, 0u);

  for (auto &lt : lifetimes) {
    const auto &res = resources_[lt.resource_id];
    u32 assigned = U32_MAX;
    u64 best_buf_bytes = ~0ull;

    for (u32 s = 0; s < static_cast<u32>(alias_slots.size()); ++s) {
      const auto &slot = alias_slots[s];
      if (slot.last_exec_order >= lt.first_exec_order) {
        continue;
      }
      if (slot.kind != res.kind || slot.dedicated || res.dedicated) {
        continue;
      }
      if (res.kind == rhi::ResourceKind::Texture) {
        if (slot.format == res.format && slot.width == res.width && slot.height == res.height &&
            slot.usage == res.usage && slot.samples == res.samples) {
          assigned = s;
          break;
        }
      } else {
        /* Best-fit >= transient buffer aliasing: smaller buffers can reuse a
         * non-overlapping larger transient buffer slot. */
        if (slot.buffer_bytes >= res.buffer_bytes && slot.buffer_bytes < best_buf_bytes) {
          assigned = s;
          best_buf_bytes = slot.buffer_bytes;
        }
      }
    }

    if (assigned != U32_MAX) {
      auto &slot = alias_slots[assigned];
      alias_predecessor[lt.resource_id] = slot.last_resource_id;
      aliased[lt.resource_id] = 1u;
      aliased[slot.first_resource_id] = 1u;
      slot.last_exec_order = lt.last_exec_order;
      slot.last_resource_id = lt.resource_id;
    } else {
      assigned = static_cast<u32>(alias_slots.size());
      alias_slots.push_back(AliasSlot{
          .last_exec_order = lt.last_exec_order,
          .last_resource_id = lt.resource_id,
          .kind = res.kind,
          .format = res.format,
          .width = res.width,
          .height = res.height,
          .buffer_bytes = res.buffer_bytes,
          .usage = res.usage,
          .samples = res.samples,
          .first_resource_id = lt.resource_id,
          .dedicated = res.dedicated,
      });
    }
    lt.alias_slot = assigned;
  }

  std::sort(lifetimes.begin(), lifetimes.end(),
            [](const ResourceLifetime &a, const ResourceLifetime &b) {
              return a.resource_id < b.resource_id;
            });
  compiled_.resource_lifetimes.assign(lifetimes.begin(), lifetimes.end());
  compiled_.alias_slot_count = static_cast<u32>(alias_slots.size());

  /* Step 6: Emit per-pass Texture/Buffer barriers (with PipelineStage),
   * accumulated WAR reader scopes and aliasing transitions. Every pass records on
   * one queue, in order, so no cross-queue synchronization is needed. */
  if (compiled_.per_pass_barriers.size() < exec_count) {
    compiled_.per_pass_barriers.resize(exec_count);
  }

  auto &states = scratch_.states;
  states.assign(res_count, ResourceState{});
  for (u32 r = 0; r < res_count; ++r) {
    if (resources_[r].initial_layout != rhi::ImageLayout::Undefined) {
      states[r].last_layout = resources_[r].initial_layout;
      states[r].last_stage = rhi::PipelineStage::AllCommands;
      states[r].last_access = rhi::AccessFlags::MemoryWrite;
    }
  }

  auto transition = [&](u32 exec_i, u32 pass_idx, const ResourceUsage &u) {
    auto &st = states[u.resource_id];
    const auto &res = resources_[u.resource_id];
    const auto q = passes_[pass_idx].queue;
    auto &bucket = compiled_.per_pass_barriers[exec_i];
    const auto dst_st = DerivePipelineStage(q, u.access, u.layout, u.stage);
    const bool is_write = IsWriteAccess(u.access);
    const bool is_aliased_first_use = st.last_pass == U32_MAX && aliased[u.resource_id] != 0u;

    rhi::PipelineStage src_stage = st.last_stage;
    rhi::AccessFlags src_access = st.last_access;
    rhi::ImageLayout old_layout = st.last_layout;
    if (is_aliased_first_use) {
      /* The memory last held another resource: wait for its final scope and
       * discard. A slot's first occupant follows the last occupant of the
       * previous execution, which this compile does not know. */
      const u32 predecessor = alias_predecessor[u.resource_id];
      if (predecessor == U32_MAX) {
        src_stage = rhi::PipelineStage::AllCommands;
        src_access = rhi::AccessFlags::MemoryWrite;
      } else {
        const auto &prev = states[predecessor];
        src_stage = prev.writer_stage |
                    (prev.has_accumulated_reads ? prev.accumulated_read_stages : prev.last_stage);
        src_access =
            prev.writer_access |
            (prev.has_accumulated_reads ? prev.accumulated_read_accesses : prev.last_access);
      }
      old_layout = rhi::ImageLayout::Undefined;
    } else if (st.has_accumulated_reads && (is_write || (res.kind == rhi::ResourceKind::Texture &&
                                                         st.last_layout != u.layout))) {
      /* WAR / layout-transition barrier must cover all concurrent readers
       * since the last write. */
      src_stage = st.accumulated_read_stages;
      src_access = st.accumulated_read_accesses;
    }

    const bool unsynchronized_read = !is_write && st.writer_stage != rhi::PipelineStage::None &&
                                     (st.accumulated_read_stages & dst_st) != dst_st;
    if (unsynchronized_read) {
      src_stage |= st.writer_stage;
      src_access |= st.writer_access;
    }

    if (res.kind == rhi::ResourceKind::Texture) {
      const bool needs_barrier = unsynchronized_read || is_aliased_first_use ||
                                 (old_layout != u.layout) || (st.last_access != u.access) ||
                                 (st.last_pass != U32_MAX && st.last_pass != pass_idx && is_write);
      if (needs_barrier) {
        const rhi::TextureBarrierDesc tb{
            .resource_id = u.resource_id,
            .src_stage = src_stage,
            .dst_stage = dst_st,
            .src_access = src_access,
            .dst_access = u.access,
            .old_layout = old_layout,
            .new_layout = u.layout,
            .aliasing = is_aliased_first_use,
        };
        bucket.texture_barriers.push_back(tb);
        compiled_.texture_barriers.push_back(tb);
      }
      st.last_layout = u.layout;
    } else {
      const bool needs_barrier = unsynchronized_read || is_aliased_first_use ||
                                 (st.last_access != u.access) ||
                                 (st.last_pass != U32_MAX && st.last_pass != pass_idx && is_write);
      if (needs_barrier) {
        const rhi::BufferBarrierDesc bb{
            .resource_id = u.resource_id,
            .src_stage = src_stage,
            .dst_stage = dst_st,
            .src_access = src_access,
            .dst_access = u.access,
            .offset = 0,
            .size = res.buffer_bytes,
            .aliasing = is_aliased_first_use,
        };
        bucket.buffer_barriers.push_back(bb);
        compiled_.buffer_barriers.push_back(bb);
      }
    }

    st.last_pass = pass_idx;
    st.last_stage = dst_st;
    st.last_access = u.access;
    if (is_write) {
      st.writer_stage = dst_st;
      st.writer_access = u.access;
      st.accumulated_read_stages = rhi::PipelineStage::None;
      st.accumulated_read_accesses = rhi::AccessFlags::None;
      st.has_accumulated_reads = false;
    } else {
      st.accumulated_read_stages |= dst_st;
      st.accumulated_read_accesses |= u.access;
      st.has_accumulated_reads = true;
    }
  };

  for (u32 exec_i = 0; exec_i < exec_count; ++exec_i) {
    const u32 pass_idx = compiled_.executed_pass_indices[exec_i];
    const auto &pass = passes_[pass_idx];
    for (const auto &read : pass.reads) {
      if (std::ranges::find(pass.writes, read.resource_id, &ResourceUsage::resource_id) ==
          pass.writes.end())
        transition(exec_i, pass_idx, read);
    }
    for (auto write : pass.writes) {
      write.stage = DerivePipelineStage(pass.queue, write.access, write.layout, write.stage);
      for (const auto &read : pass.reads)
        if (read.resource_id == write.resource_id) {
          write.stage |= DerivePipelineStage(pass.queue, read.access, read.layout, read.stage);
          write.access |= read.access;
        }
      transition(exec_i, pass_idx, write);
    }
  }

  compiled_ok_ = true;
  return {};
}

VoidResult FrameGraph::Execute(PassContext &ctx, const FrameDebugHooks *hooks) {
  if (!compiled_ok_) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "FrameGraph must be compiled before Execute"});
  }

  const bool should_dump = config_.dump_graphs || (hooks != nullptr && hooks->dump_graphs);
  if (should_dump) {
    std::string dump = DumpGraphOneLine();
    if (dump != last_dump_) {
      last_dump_ = std::move(dump);
      if (hooks != nullptr && hooks->dump_graph_sink != nullptr) {
        hooks->dump_graph_sink(last_dump_);
      } else {
        MOSAIC_LOG_INFO(logcat::LogRender, "Frame graph: {}", last_dump_);
      }
    }
  }

  const u64 effective_capture_frame = (hooks != nullptr && hooks->capture_frame != ~0ull)
                                          ? hooks->capture_frame
                                          : config_.capture_frame;
  const bool should_capture =
      (effective_capture_frame != ~0ull) && (ctx.frame_index == effective_capture_frame);

  if (should_capture && hooks != nullptr && hooks->trigger_capture != nullptr) {
    hooks->trigger_capture(ctx.frame_index);
  }

  for (size_t i = 0; i < compiled_.executed_pass_indices.size(); ++i) {
    const u32 idx = compiled_.executed_pass_indices[i];
    const auto &p = passes_[idx];
    const auto &bucket = compiled_.per_pass_barriers[i];

    if (hooks && hooks->begin_pass_label) {
      hooks->begin_pass_label(p.name);
    }

    if (ctx.rhi_sink != nullptr) {
      for (const auto &tb : bucket.texture_barriers) {
        ctx.rhi_sink->EmitTextureBarrier(tb);
      }
      for (const auto &bb : bucket.buffer_barriers) {
        ctx.rhi_sink->EmitBufferBarrier(bb);
      }
      ctx.rhi_sink->BeginPass(p.name, p.queue, p.attachments);
    }

    if (p.execute) {
      const bool nested = ctx.graph_owns_pass;
      ctx.graph_owns_pass = true;
      auto r = p.execute(ctx);
      ctx.graph_owns_pass = nested;
      if (!r) {
        if (ctx.rhi_sink != nullptr) {
          ctx.rhi_sink->EndPass();
          ctx.rhi_sink->AbortFrame();
        }
        if (hooks && hooks->end_pass_label) {
          hooks->end_pass_label();
        }
        return r;
      }
    }

    if (ctx.rhi_sink != nullptr) {
      ctx.rhi_sink->EndPass();
    }
    if (hooks && hooks->end_pass_label) {
      hooks->end_pass_label();
    }
  }

  return ctx.rhi_sink ? ctx.rhi_sink->FinishFrame() : VoidResult{};
}

void FrameGraph::Reset() {
  resources_.clear();
  passes_.clear();
  scratch_.states.clear();
  ClearCompiledRetainingCapacity();
  compiled_ok_ = false;
}

std::string FrameGraph::DumpGraphOneLine() const {
  std::string out;
  for (size_t i = 0; i < compiled_.executed_pass_indices.size(); ++i) {
    const u32 idx = compiled_.executed_pass_indices[i];
    const auto &p = passes_[idx];
    if (i > 0u) {
      out += " -> ";
    }
    out += p.name;
    out += "[";
    out += QueueTag(p.queue);
    out += "]";
  }
  return out;
}

} /* namespace mosaic::gfx */
