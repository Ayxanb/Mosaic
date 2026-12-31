#include <mosaic/core/jobsystem.hpp>
#include <mosaic/core/profiler.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/profiling.hpp>
#include <mosaic/ecs/registry_freeze.hpp>
#include <mosaic/ecs/system_scheduler.hpp>
#include <mosaic/ecs/world.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "ecs_log.hpp"

namespace mosaic::ecs {

namespace {

bool ModuleAllowed(const ExecutionFilter &filter, u16 owner_module) noexcept {
  return filter.active_modules.empty() ||
         std::ranges::contains(filter.active_modules, owner_module);
}

} /* namespace */

SystemScheduler::CompiledPhaseDag &SystemScheduler::DomainDags::GetOrCreate(StageId stage) {
  if (stage < kFastPhaseCount) {
    auto &slot = fast[stage];
    /* Not emplace(): Clang 19 calls the nested type not default constructible. */
    if (!slot)
      slot = CompiledPhaseDag{};
    return *slot;
  }
  return custom[stage];
}

void SystemScheduler::Clear() {
  MOSAIC_CHECK(!RegistriesFrozen(), "Clear requires a quiescent scheduler");
  nodes_.clear();
  for (auto &domain : phase_dags_)
    domain.Clear();
  named_stages_.clear();
  next_custom_stage_id_ = kFirstCustomStageId;
  profile_windows_ = {};
}

StageId SystemScheduler::RegisterStage(std::string_view name) {
  MOSAIC_CHECK(!name.empty(), "SystemScheduler::RegisterStage requires a non-empty stage name");
  if (const auto it = named_stages_.find(name); it != named_stages_.end())
    return it->second;
  const StageId id = next_custom_stage_id_++;
  named_stages_.emplace(std::string(name), id);
  return id;
}

StageId SystemScheduler::FindStage(std::string_view name) const noexcept {
  const auto it = named_stages_.find(name);
  return it == named_stages_.end() ? kInvalidStageId : it->second;
}

VoidResult SystemScheduler::Register(std::unique_ptr<System> system, u16 owner_module) {
  const auto reject = [](std::string message) -> VoidResult {
    return std::unexpected(Error(ErrorCategory::InvalidArgument, std::move(message)));
  };
  if (!system)
    return reject("Cannot register a null system");
  SystemDescription desc = system->Describe();
  if (desc.name.empty())
    return reject("Cannot register a system without a name");
  if (RegistriesFrozen())
    return reject(std::format("Cannot register system '{}': registries are frozen outside startup "
                              "and reload quiescence windows",
                              desc.name));
  if (static_cast<u32>(desc.domain) >= kSystemDomainCount || desc.phase.value == kInvalidStageId)
    return reject(std::format("System '{}' has an invalid domain or stage", desc.name));
  for (const Node &n : nodes_)
    if (n.desc.name == desc.name)
      return reject(std::format("System '{}' is already registered", desc.name));

  CompiledAccess access{};
  for (const ComponentId id : desc.reads) {
    access.comp_reads.Set(id);
    access.comp_all.Set(id);
  }
  for (const ComponentId id : desc.writes) {
    access.comp_writes.Set(id);
    access.comp_all.Set(id);
  }
  for (const ResourceId id : desc.read_resources) {
    access.res_reads.Set(id);
    access.res_all.Set(id);
  }
  for (const ResourceId id : desc.write_resources) {
    access.res_writes.Set(id);
    access.res_all.Set(id);
  }

  nodes_.push_back(Node{.system = std::move(system),
                        .desc = std::move(desc),
                        .access = std::move(access),
                        .owner_module = owner_module});
  stale_ = true;
  return {};
}

void SystemScheduler::UnregisterModule(u16 owner_module) {
  if (IsPermanentModule(owner_module))
    return;
  std::erase_if(nodes_,
                [owner_module](const Node &node) { return node.owner_module == owner_module; });
  for (auto &by_phase : phase_dags_)
    by_phase.Clear();
  stale_ = true;
}

VoidResult SystemScheduler::BuildPhase(SystemDomain domain, StageId stage, CompiledPhaseDag &out) {
  out.Clear();
  const auto fail = [&out](std::string message) -> VoidResult {
    out.Clear();
    out.build_failed = true;
    out.build_error = Error(ErrorCategory::InvalidArgument, std::move(message));
    return std::unexpected(out.build_error);
  };

  for (u32 index = 0; index < static_cast<u32>(nodes_.size()); ++index) {
    if (nodes_[index].desc.domain == domain && nodes_[index].desc.phase.value == stage) {
      out.node_indices.push_back(index);
      if (nodes_[index].desc.main_thread_only)
        out.has_main_thread_nodes = true;
    }
  }

  const u32 count = static_cast<u32>(out.node_indices.size());
  std::vector<std::vector<u32>> adj(count);
  std::vector<u32> in_degree(count, 0u);
  /* Bitset transitive closure: reach[a].Test(b) == true iff a is ordered before
   * b. */
  std::vector<detail::DynamicBitset> reach(count);

  const auto add_ordered = [&](u32 before, u32 after) {
    if (!std::ranges::contains(adj[before], after)) {
      adj[before].push_back(after);
      ++in_degree[after];
    }
    reach[before].Set(after);
    reach[before].OrWith(reach[after]);
    for (u32 x = 0u; x < count; ++x) {
      if (reach[x].Test(before)) {
        reach[x].Set(after);
        reach[x].OrWith(reach[after]);
      }
    }
  };
  /* Whether what `writer` writes keeps `other` from running beside it. */
  const auto conflicts = [&](u32 writer, u32 other) noexcept {
    const Node &a = nodes_[out.node_indices[writer]];
    const Node &b = nodes_[out.node_indices[other]];
    return a.desc.exclusive || b.desc.exclusive ||
           a.access.comp_writes.Intersects(b.access.comp_all) ||
           a.access.res_writes.Intersects(b.access.res_all);
  };

  /* Explicit ordering (SystemDescription::before/after) comes first, so that the implicit data
     hazards are oriented along it. */
  for (u32 local = 0u; local < count; ++local) {
    const SystemDescription &d = nodes_[out.node_indices[local]].desc;
    const auto resolve = [&](std::string_view name) -> u32 {
      for (u32 j = 0u; j < count; ++j)
        if (nodes_[out.node_indices[j]].desc.name == name)
          return j;
      return U32_MAX;
    };
    for (const std::string_view name : d.before) {
      const u32 other = resolve(name);
      if (other == U32_MAX)
        return fail(std::format("System '{}' runs before unknown system '{}'", d.name, name));
      if (other != local)
        add_ordered(local, other);
    }
    for (const std::string_view name : d.after) {
      const u32 other = resolve(name);
      if (other == U32_MAX)
        return fail(std::format("System '{}' runs after unknown system '{}'", d.name, name));
      if (other != local)
        add_ordered(other, local);
    }
  }

  /* Then the data hazards that explicit ordering leaves open: first the one-directional ones, where
     the writer runs first, then the mutual ones, in registration order. */
  for (const bool mutual : {false, true}) {
    for (u32 a = 0u; a < count; ++a) {
      for (u32 b = a + 1u; b < count; ++b) {
        if (reach[a].Test(b) || reach[b].Test(a))
          continue;
        const bool a_first = conflicts(a, b);
        const bool b_first = conflicts(b, a);
        if (a_first && b_first == mutual)
          add_ordered(a, b);
        else if (b_first && !a_first)
          add_ordered(b, a);
      }
    }
  }

  /* Build CSR adjacency and initial in-degrees, plus topological layers for
   * diagnostics. */
  out.initial_in_degree = in_degree;
  out.edge_offsets.resize(static_cast<size_t>(count) + 1u, 0u);
  u32 total_edges = 0u;
  for (u32 i = 0u; i < count; ++i) {
    out.edge_offsets[i] = total_edges;
    total_edges += static_cast<u32>(adj[i].size());
  }
  out.edge_offsets[count] = total_edges;
  out.edge_targets.reserve(total_edges);
  for (u32 i = 0u; i < count; ++i)
    for (const u32 target : adj[i])
      out.edge_targets.push_back(target);

  std::vector<u32> ready;
  for (u32 i = 0u; i < count; ++i) {
    if (in_degree[i] == 0u) {
      ready.push_back(i);
      out.roots.push_back(i);
    }
  }

  std::vector<u32> remaining = in_degree;
  u32 processed = 0u;
  while (!ready.empty()) {
    std::vector<u32> layer;
    layer.reserve(ready.size());
    for (const u32 local : ready)
      layer.push_back(out.node_indices[local]);
    out.layers.push_back(std::move(layer));
    processed += static_cast<u32>(ready.size());

    std::vector<u32> next;
    for (const u32 local : ready) {
      for (u32 e = out.edge_offsets[local]; e < out.edge_offsets[local + 1u]; ++e) {
        const u32 dep = out.edge_targets[e];
        if (--remaining[dep] == 0u)
          next.push_back(dep);
      }
    }
    ready = std::move(next);
  }

  if (processed != count) {
    /* Extract the exact named cycle path (e.g. "Dependency cycle detected: A ->
     * B -> A"). */
    std::vector<u8> color(count, 0u); /* 0 = unvisited, 1 = visiting, 2 = done */
    std::vector<u32> stack;
    stack.reserve(count);
    std::string cycle_msg;

    const auto find_cycle = [&](auto &&self, u32 u) -> bool {
      color[u] = 1u;
      stack.push_back(u);
      for (const u32 v : adj[u]) {
        if (remaining[v] == 0u)
          continue;
        if (color[v] == 1u) {
          const auto it = std::find(stack.begin(), stack.end(), v);
          cycle_msg = "Dependency cycle detected: ";
          for (auto cur = it; cur != stack.end(); ++cur) {
            cycle_msg += nodes_[out.node_indices[*cur]].desc.name;
            cycle_msg += " -> ";
          }
          cycle_msg += nodes_[out.node_indices[v]].desc.name;
          return true;
        }
        if (color[v] == 0u && self(self, v))
          return true;
      }
      stack.pop_back();
      color[u] = 2u;
      return false;
    };

    for (u32 i = 0u; i < count; ++i) {
      if (remaining[i] > 0u && color[i] == 0u) {
        if (find_cycle(find_cycle, i))
          break;
      }
    }
    return fail(std::move(cycle_msg));
  }

  return {};
}

VoidResult SystemScheduler::Build() {
  stale_ = false;
  for (auto &domain_dags : phase_dags_)
    domain_dags.Clear();

  std::array<std::vector<StageId>, kSystemDomainCount> stages_by_domain;
  for (const Node &node : nodes_) {
    const u32 domain_idx = static_cast<u32>(node.desc.domain);
    stages_by_domain[domain_idx].push_back(node.desc.phase.value);
  }

  VoidResult first_error{};
  for (u32 domain = 0u; domain < kSystemDomainCount; ++domain) {
    auto &stages = stages_by_domain[domain];
    std::sort(stages.begin(), stages.end());
    stages.erase(std::unique(stages.begin(), stages.end()), stages.end());

    for (const StageId stage : stages) {
      CompiledPhaseDag &dag = phase_dags_[domain].GetOrCreate(stage);
      VoidResult res = BuildPhase(static_cast<SystemDomain>(domain), stage, dag);
      if (!res && first_error)
        first_error = std::move(res);
    }
  }
  return first_error;
}

void SystemScheduler::ExecuteSingleNode(u32 global_idx, const SystemContext &base_context) {
  Node &node = nodes_[global_idx];
  const ModuleScope scope(node.owner_module);

  SystemContext local_ctx = base_context;
  local_ctx.last_run_tick = node.last_run_tick;
  local_ctx.current_tick = local_ctx.world ? local_ctx.world->CurrentTick() : 0u;

  if (ecs::detail::SystemProfilingEnabled()) {
    f64 parallel_ms = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    f64 *const outer = ecs::detail::CurrentNodeParallelAccum();
    ecs::detail::SetCurrentNodeParallelAccum(&parallel_ms);
    node.system->Execute(local_ctx);
    ecs::detail::SetCurrentNodeParallelAccum(outer);
    const f64 ms =
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
    node.accum_ms += ms;
    node.accum_parallel_ms += parallel_ms;
  } else {
    node.system->Execute(local_ctx);
  }

  /* Advancing after the run keeps this system's own writes at or below last_run_tick and puts every
     later write above it. Systems running alongside cannot touch what it reads. */
  if (World *world = local_ctx.world) {
    const u32 next = world->AdvanceTick();
    node.last_run_tick = next > 1u ? next - 1u : U32_MAX;
  }
}

VoidResult SystemScheduler::Run(SystemDomain domain, std::string_view stage_name,
                                SystemContext &context, const ExecutionFilter &filter) {
  const StageId id = FindStage(stage_name);
  if (id == kInvalidStageId)
    return {};
  return Run(domain, SystemPhase{id}, context, filter);
}

VoidResult SystemScheduler::Run(SystemDomain domain, SystemPhase phase, SystemContext &context,
                                const ExecutionFilter &filter) {
  MOSAIC_PROFILE_ZONE_N("ECS phase");
  context.domain = domain;
  MOSAIC_CHECK(static_cast<u32>(domain) < kSystemDomainCount,
               "SystemScheduler::Run: SystemDomain out of range");
  MOSAIC_CHECK(domain != SystemDomain::Simulation || context.world != nullptr,
               "SystemScheduler::Run: simulation domain requires a world");
  if (stale_)
    (void)Build(); /* a stage's failure is kept on it and returned below */
  if (World *world = context.world; world && !world->IsIteratingQueries()) {
    world->MaintainChangeTicks();
    for (Node &node : nodes_)
      node.last_run_tick = ClampChangeTick(node.last_run_tick, world->CurrentTick());
  }

  const CompiledPhaseDag *dag_ptr = phase_dags_[static_cast<u32>(domain)].Find(phase.value);
  if (!dag_ptr)
    return {};

  const CompiledPhaseDag &dag = *dag_ptr;
  if (dag.build_failed)
    return std::unexpected(dag.build_error);

  if (ecs::detail::SystemProfilingEnabled())
    AdvanceProfileWindow(domain, context.frame);

  const u32 count = static_cast<u32>(dag.node_indices.size());

  if (count == 1u || context.deterministic) {
    for (const std::vector<u32> &layer : dag.layers)
      for (const u32 global_idx : layer)
        if (ModuleAllowed(filter, nodes_[global_idx].owner_module))
          ExecuteSingleNode(global_idx, context);
  } else {
    /* Barrier-free lock-free atomic in-degree DAG dispatch.
       Each counter occupies its own 64-byte cache line so sibling parallel
       systems decrementing fan-in dependencies never false-share.
       Stack-allocated for up to 64 systems per stage (zero heap allocations).
     */
    struct alignas(64) PaddedCounter {
      std::atomic<u32> value{0u};
    };
    static constexpr u32 kInlineNodes = 64u;
    std::array<PaddedCounter, kInlineNodes> inline_rem;
    std::unique_ptr<PaddedCounter[]> heap_rem;
    PaddedCounter *remaining = inline_rem.data();
    if (count > kInlineNodes) {
      heap_rem = std::make_unique<PaddedCounter[]>(count);
      remaining = heap_rem.get();
    }
    for (u32 i = 0u; i < count; ++i)
      remaining[i].value.store(dag.initial_in_degree[i], std::memory_order_relaxed);

    struct DagRunState {
      SystemScheduler *self = nullptr;
      const CompiledPhaseDag *dag = nullptr;
      const SystemContext *base_context = nullptr;
      const ExecutionFilter *filter = nullptr;
      PaddedCounter *remaining = nullptr;
      alignas(64) std::atomic<u32> pending_nodes{0u};
      std::mutex main_mutex;
      std::deque<u32> main_ready;
      std::atomic<u32> main_ready_count{0u};
      std::atomic<u32> main_wake_epoch{0u};
      jobsystem::Counter worker_counter;

      void NotifyMain() noexcept {
        main_wake_epoch.fetch_add(1u, std::memory_order_release);
        main_wake_epoch.notify_one();
      }

      void EnqueueMain(u32 local_idx) {
        {
          std::scoped_lock lk(main_mutex);
          main_ready.push_back(local_idx);
        }
        main_ready_count.fetch_add(1u, std::memory_order_release);
        NotifyMain();
      }

      u32 PopMain() {
        if (main_ready_count.load(std::memory_order_acquire) == 0u)
          return U32_MAX;
        std::scoped_lock lk(main_mutex);
        if (main_ready.empty())
          return U32_MAX;
        const u32 idx = main_ready.front();
        main_ready.pop_front();
        main_ready_count.fetch_sub(1u, std::memory_order_release);
        return idx;
      }

      [[nodiscard]] bool NeedsMain(u32 local_idx) const {
        const Node &node = self->nodes_[dag->node_indices[local_idx]];
        return node.desc.main_thread_only && ModuleAllowed(*filter, node.owner_module);
      }

      void Submit(u32 local_idx) {
        worker_counter.Submit(
            [this, local_idx](const jobsystem::JobArgs &) { ExecuteChain(local_idx, false); });
      }

      void ExecuteChain(u32 start_local, bool on_main_drain) {
        u32 current = start_local;
        while (current != U32_MAX) {
          const u32 global_idx = dag->node_indices[current];
          if (ModuleAllowed(*filter, self->nodes_[global_idx].owner_module))
            self->ExecuteSingleNode(global_idx, *base_context);

          u32 next_inline = U32_MAX;
          for (u32 e = dag->edge_offsets[current]; e < dag->edge_offsets[current + 1u]; ++e) {
            const u32 dep = dag->edge_targets[e];
            if (remaining[dep].value.fetch_sub(1u, std::memory_order_acq_rel) != 1u)
              continue;
            const bool need_main = NeedsMain(dep);
            if (need_main == on_main_drain && next_inline == U32_MAX) {
              /* Tail-continuation avoids deque push/pop along serial chains. */
              next_inline = dep;
            } else if (need_main) {
              EnqueueMain(dep);
            } else {
              Submit(dep);
            }
          }

          if (pending_nodes.fetch_sub(1u, std::memory_order_acq_rel) == 1u &&
              dag->has_main_thread_nodes) {
            NotifyMain();
          }
          current = next_inline;
        }
      }
    };

    DagRunState state;
    state.self = this;
    state.dag = &dag;
    state.base_context = &context;
    state.filter = &filter;
    state.remaining = remaining;
    state.pending_nodes.store(count, std::memory_order_release);

    if (!dag.has_main_thread_nodes) {
      /* All nodes can run on any worker; the caller runs the last root itself. */
      for (const u32 root : std::span(dag.roots).first(dag.roots.size() - 1u))
        state.Submit(root);
      state.ExecuteChain(dag.roots.back(), false);
      state.worker_counter.Wait();
    } else {
      /* Calling thread owns main_thread_only nodes; workers run all others
       * concurrently. */
      for (const u32 root : dag.roots) {
        if (state.NeedsMain(root))
          state.EnqueueMain(root);
        else
          state.Submit(root);
      }

      while (state.pending_nodes.load(std::memory_order_acquire) > 0u) {
        if (const u32 main_node = state.PopMain(); main_node != U32_MAX) {
          state.ExecuteChain(main_node, true);
          continue;
        }
        const u32 epoch = state.main_wake_epoch.load(std::memory_order_acquire);
        if (state.main_ready_count.load(std::memory_order_acquire) > 0u ||
            state.pending_nodes.load(std::memory_order_acquire) == 0u) {
          continue;
        }
        state.main_wake_epoch.wait(epoch, std::memory_order_acquire);
      }
      state.worker_counter.Wait();
    }
  }

  return {};
}

/* Run() executes once per phase, so frames are counted by SystemContext::frame.
   The report goes out as a new frame starts, when the window holds whole
   frames only. */
void SystemScheduler::AdvanceProfileWindow(SystemDomain domain, u64 frame) {
  constexpr u32 kWindowFrames = 60u;
  const u32 domain_index = static_cast<u32>(domain);
  ProfileWindow &window = profile_windows_[domain_index];
  if (window.last_frame == frame)
    return;
  window.last_frame = frame;
  if (window.frames < kWindowFrames) {
    ++window.frames;
    return;
  }
  window.frames = 1u;

  std::vector<const Node *> ranked;
  ranked.reserve(nodes_.size());
  for (const Node &n : nodes_) {
    if (n.desc.domain != domain)
      continue;
    ranked.push_back(&n);
  }

  std::sort(ranked.begin(), ranked.end(),
            [](const Node *a, const Node *b) { return a->accum_ms > b->accum_ms; });

  MOSAIC_LOG_INFO(logcat::LogECS, "Per-system average over {} frames (domain {}):", kWindowFrames,
                  domain_index);

  for (const Node *n : ranked) {
    const f64 avg = n->accum_ms / kWindowFrames;
    const f64 par = n->accum_parallel_ms / kWindowFrames;
    if (avg < 0.01)
      break;
    MOSAIC_LOG_INFO(logcat::LogECS, "  {:<28} {:>7.2f} ms   parallel {:>7.2f} ms", n->desc.name,
                    avg, par);
  }

  for (Node &n : nodes_) {
    if (n.desc.domain != domain)
      continue;
    n.accum_ms = 0.0;
    n.accum_parallel_ms = 0.0;
  }
}

std::span<const std::vector<u32>> SystemScheduler::ExecutionLayers(SystemDomain domain,
                                                                   SystemPhase phase) const {
  const CompiledPhaseDag *dag_ptr = phase_dags_[static_cast<u32>(domain)].Find(phase.value);
  if (!dag_ptr)
    return {};
  return dag_ptr->layers;
}

std::string_view SystemScheduler::SystemNameAt(u32 node) const noexcept {
  return node < nodes_.size() ? nodes_[node].desc.name : std::string_view{};
}

u32 SystemScheduler::EdgeCount(SystemDomain domain, SystemPhase phase) const noexcept {
  const CompiledPhaseDag *dag_ptr = phase_dags_[static_cast<u32>(domain)].Find(phase.value);
  if (!dag_ptr)
    return 0u;
  return static_cast<u32>(dag_ptr->edge_targets.size());
}

} /* namespace mosaic::ecs */
