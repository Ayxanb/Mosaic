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
#include <string>
#include <vector>

#include "ecs_log.hpp"

namespace mosaic::ecs {

namespace {

bool ModuleAllowed(const ExecutionFilter &filter, u16 owner_module) noexcept {
  if (filter.active_modules.empty())
    return true;
  return std::find(filter.active_modules.begin(), filter.active_modules.end(), owner_module) !=
         filter.active_modules.end();
}

} /* namespace */

SystemScheduler::CompiledPhaseDag &SystemScheduler::DomainDags::GetOrCreate(StageId stage) {
  if (stage < kFastPhaseCount) {
    auto &slot = fast[stage];
    if (!slot.has_value()) {
      CompiledPhaseDag empty;
      slot.emplace(std::move(empty));
    }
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
  if (count == 0u)
    return {};

  std::vector<std::vector<u32>> adj(count);
  std::vector<u32> in_degree(count, 0u);
  /* Bitset transitive closure: reach[a].Test(b) == true iff a is ordered before
   * b. */
  std::vector<detail::DynamicBitset> reach(count);

  const auto add_edge = [&](u32 before, u32 after) {
    if (std::find(adj[before].begin(), adj[before].end(), after) == adj[before].end()) {
      adj[before].push_back(after);
      ++in_degree[after];
    }
  };

  const auto add_ordered = [&](u32 before, u32 after) {
    add_edge(before, after);
    reach[before].Set(after);
    reach[before].OrWith(reach[after]);
    for (u32 x = 0u; x < count; ++x) {
      if (reach[x].Test(before)) {
        reach[x].Set(after);
        reach[x].OrWith(reach[after]);
      }
    }
  };

  /* O(words) bitwise write->read and write->write hazard test across both id
   * spaces. */
  const auto hazard = [&](const CompiledAccess &writer, const CompiledAccess &other) noexcept {
    return writer.comp_writes.Intersects(other.comp_all) ||
           writer.res_writes.Intersects(other.res_all);
  };

  /* Pass 1: explicit semantic ordering (SystemDescription::before/after) first
     so transitive reachability is established before orienting implicit data
     hazards. */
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

  /* Pass 2: one-directional data hazards (write->read), only when neither
     direction is already ordered by explicit constraints or transitive closure.
   */
  for (u32 a = 0u; a < count; ++a) {
    for (u32 b = a + 1u; b < count; ++b) {
      if (reach[a].Test(b) || reach[b].Test(a))
        continue;
      const Node &na = nodes_[out.node_indices[a]];
      const Node &nb = nodes_[out.node_indices[b]];

      const bool a_before_b =
          na.desc.exclusive || nb.desc.exclusive || hazard(na.access, nb.access);
      const bool b_before_a =
          na.desc.exclusive || nb.desc.exclusive || hazard(nb.access, na.access);

      if (a_before_b && !b_before_a)
        add_ordered(a, b);
      else if (b_before_a && !a_before_b)
        add_ordered(b, a);
    }
  }

  /* Pass 3: mutual conflicts (write-write ties, exclusive pairs) broken
     deterministically by registration order when not already ordered by
     closure. */
  for (u32 a = 0u; a < count; ++a) {
    for (u32 b = a + 1u; b < count; ++b) {
      if (reach[a].Test(b) || reach[b].Test(a))
        continue;
      const Node &na = nodes_[out.node_indices[a]];
      const Node &nb = nodes_[out.node_indices[b]];

      const bool a_before_b =
          na.desc.exclusive || nb.desc.exclusive || hazard(na.access, nb.access);
      const bool b_before_a =
          na.desc.exclusive || nb.desc.exclusive || hazard(nb.access, na.access);

      if (a_before_b && b_before_a)
        add_ordered(a, b);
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
    if (cycle_msg.empty()) {
      cycle_msg = std::format("Dependency cycle detected in stage {}", stage);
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
    struct ScopedParallelAccum {
      f64 *prev = nullptr;
      explicit ScopedParallelAccum(f64 *next) noexcept
          : prev(ecs::detail::CurrentNodeParallelAccum()) {
        ecs::detail::SetCurrentNodeParallelAccum(next);
      }
      ~ScopedParallelAccum() noexcept { ecs::detail::SetCurrentNodeParallelAccum(prev); }
      ScopedParallelAccum(const ScopedParallelAccum &) = delete;
      ScopedParallelAccum &operator=(const ScopedParallelAccum &) = delete;
    };

    f64 parallel_ms = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    {
      const ScopedParallelAccum accum_guard(&parallel_ms);
      node.system->Execute(local_ctx);
    }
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
  } else if (count > 1u) {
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

      void ExecuteChain(u32 start_local, bool on_main_drain) {
        u32 current = start_local;
        while (current != U32_MAX) {
          const u32 global_idx = dag->node_indices[current];
          if (ModuleAllowed(*filter, self->nodes_[global_idx].owner_module)) {
            self->ExecuteSingleNode(global_idx, *base_context);
          }

          u32 next_inline = U32_MAX;
          for (u32 e = dag->edge_offsets[current]; e < dag->edge_offsets[current + 1u]; ++e) {
            const u32 dep = dag->edge_targets[e];
            if (remaining[dep].value.fetch_sub(1u, std::memory_order_acq_rel) != 1u)
              continue;

            const u32 dep_global = dag->node_indices[dep];
            const bool need_main = self->nodes_[dep_global].desc.main_thread_only &&
                                   ModuleAllowed(*filter, self->nodes_[dep_global].owner_module);
            if (need_main) {
              if (on_main_drain && next_inline == U32_MAX) {
                next_inline = dep;
              } else {
                EnqueueMain(dep);
              }
            } else if (!on_main_drain && next_inline == U32_MAX) {
              /* Tail-continuation avoids deque push/pop along serial chains. */
              next_inline = dep;
            } else {
              worker_counter.Submit(
                  [this, dep](const jobsystem::JobArgs &) { this->ExecuteChain(dep, false); });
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
      /* All nodes can run on any worker; keep the last root inline on caller.
       */
      u32 inline_root = U32_MAX;
      for (size_t r = 0u; r < dag.roots.size(); ++r) {
        const u32 root = dag.roots[r];
        if (r + 1u == dag.roots.size()) {
          inline_root = root;
        } else {
          state.worker_counter.Submit(
              [&state, root](const jobsystem::JobArgs &) { state.ExecuteChain(root, false); });
        }
      }
      if (inline_root != U32_MAX)
        state.ExecuteChain(inline_root, false);
      state.worker_counter.Wait();
    } else {
      /* Calling thread owns main_thread_only nodes; workers run all others
       * concurrently. */
      for (const u32 root : dag.roots) {
        const u32 global_idx = dag.node_indices[root];
        const bool need_main = nodes_[global_idx].desc.main_thread_only &&
                               ModuleAllowed(filter, nodes_[global_idx].owner_module);
        if (need_main) {
          state.EnqueueMain(root);
        } else {
          state.worker_counter.Submit(
              [&state, root](const jobsystem::JobArgs &) { state.ExecuteChain(root, false); });
        }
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
