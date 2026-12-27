#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/ecs/detail/bitset.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/system.hpp>

namespace mosaic::ecs {

/// Modules enabled for a given run. Empty means all registered systems run.
struct ExecutionFilter {
  std::vector<u16> active_modules;
};

/// Orders systems of each (domain, stage) by their declared accesses and before/after names, and
/// runs independent ones in parallel. A writer runs before readers of the same data; conflicting
/// writers run in registration order.
///
/// Not thread-safe.
struct MOSAIC_ECS_API SystemScheduler {
  /// Takes ownership of `system`. Fails with InvalidArgument, without side effects, for a null or
  /// unnamed system, a duplicate name, an invalid domain or stage, or frozen registries. Takes
  /// effect at the next Build() or Run().
  [[nodiscard]] VoidResult Register(std::unique_ptr<System> system,
                                    u16 owner_module = kEngineModuleId);
  /// Removes the module's systems and discards all compiled stages, which the next Run() or
  /// Build() compiles again. A no-op for permanent modules.
  void UnregisterModule(u16 owner_module);
  /// Removes all systems and named stages; fatal while the registries are frozen.
  void Clear();
  /// Compiles every stage and returns the first failure: a dependency cycle or a before/after name
  /// that no system in the same stage has.
  [[nodiscard]] VoidResult Build();

  /// Registers a named stage; the same name returns the same id.
  [[nodiscard]] StageId RegisterStage(std::string_view name);
  /// Id of a named stage, or kInvalidStageId.
  [[nodiscard]] StageId FindStage(std::string_view name) const noexcept;

  /// Executes one compiled stage and waits for it, building first if systems were registered or
  /// removed since the last Build(). A stage that failed to build returns that error and runs
  /// nothing. Simulation requires
  /// context.world. `context` is copied per system, and the change ticks in the copy are filled in
  /// here. With context.deterministic, systems run one at a time on the calling thread in a fixed
  /// topological order.
  VoidResult Run(SystemDomain domain, SystemPhase phase, SystemContext &context,
                 const ExecutionFilter &filter = {});
  /// Run() of a named stage; an unknown name succeeds without doing anything.
  VoidResult Run(SystemDomain domain, std::string_view stage_name, SystemContext &context,
                 const ExecutionFilter &filter = {});

  /// Topological layers of node indices, for diagnostics. Invalidated by Build(),
  /// UnregisterModule() and Clear().
  [[nodiscard]] std::span<const std::vector<u32>> ExecutionLayers(SystemDomain domain,
                                                                  SystemPhase phase) const;
  /// Name of the system at a node index; empty when out of range.
  [[nodiscard]] std::string_view SystemNameAt(u32 node) const noexcept;

  /// Number of compiled edges in a (domain, stage).
  [[nodiscard]] u32 EdgeCount(SystemDomain domain, SystemPhase phase) const noexcept;

private:
  static constexpr StageId kFastPhaseCount = 16u;

  struct CompiledAccess {
    detail::DynamicBitset comp_reads;
    detail::DynamicBitset comp_writes;
    detail::DynamicBitset comp_all;
    detail::DynamicBitset res_reads;
    detail::DynamicBitset res_writes;
    detail::DynamicBitset res_all;
  };

  struct Node {
    std::unique_ptr<System> system;
    SystemDescription desc;
    CompiledAccess access;
    u16 owner_module = kEngineModuleId;
    u32 last_run_tick = 0u;
    f64 accum_ms = 0.0;
    f64 accum_parallel_ms = 0.0;
  };

  struct CompiledPhaseDag {
    std::vector<u32> node_indices;        // local [0..N-1] -> global node index
    std::vector<u32> edge_offsets;        // CSR offsets [N + 1]
    std::vector<u32> edge_targets;        // CSR outgoing dependent local indices
    std::vector<u32> initial_in_degree;   // in-degree per local node
    std::vector<u32> roots;               // local indices with in-degree 0
    std::vector<std::vector<u32>> layers; // topological layers for diagnostics
    bool build_failed = false;
    bool has_main_thread_nodes = false;
    Error build_error;

    void Clear() noexcept {
      node_indices.clear();
      edge_offsets.clear();
      edge_targets.clear();
      initial_in_degree.clear();
      roots.clear();
      layers.clear();
      build_failed = false;
      has_main_thread_nodes = false;
      build_error = Error{};
    }
  };

  // Direct O(1) array lookup for built-in phases (0..15), falling back to
  // unordered_map only for custom stages.
  struct DomainDags {
    std::array<std::optional<CompiledPhaseDag>, kFastPhaseCount> fast;
    std::unordered_map<StageId, CompiledPhaseDag> custom;

    void Clear() {
      for (auto &slot : fast)
        slot.reset();
      custom.clear();
    }

    [[nodiscard]] CompiledPhaseDag &GetOrCreate(StageId stage) {
      if (stage < kFastPhaseCount) {
        auto &slot = fast[stage];
        if (!slot.has_value())
          slot.emplace();
        return *slot;
      }
      return custom[stage];
    }

    [[nodiscard]] const CompiledPhaseDag *Find(StageId stage) const noexcept {
      if (stage < kFastPhaseCount) {
        const auto &slot = fast[stage];
        return slot.has_value() ? &(*slot) : nullptr;
      }
      const auto it = custom.find(stage);
      return it == custom.end() ? nullptr : &it->second;
    }
  };

  // Per-domain averaging window for MOSAIC_PROFILE_SYSTEMS.
  struct ProfileWindow {
    u64 last_frame = U64_MAX;
    u32 frames = 0u;
  };

  VoidResult BuildPhase(SystemDomain domain, StageId stage, CompiledPhaseDag &out);
  void ExecuteSingleNode(u32 global_idx, const SystemContext &base_context);
  void AdvanceProfileWindow(SystemDomain domain, u64 frame);

  std::vector<Node> nodes_;
  std::array<DomainDags, kSystemDomainCount> phase_dags_;
  std::unordered_map<std::string, StageId, base::TransparentStringHash,
                     base::TransparentStringEqual>
      named_stages_;
  StageId next_custom_stage_id_ = kFirstCustomStageId;
  bool stale_ = false; // nodes_ changed since the last Build()
  std::array<ProfileWindow, kSystemDomainCount> profile_windows_{};
};

} // namespace mosaic::ecs
