#include "mosaic/app/schedule.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <queue>
#include <ranges>
#include <utility>

#include "mosaic/app/app.hpp"
#include <mosaic/base/detail/cycle_path.hpp>
#include <mosaic/core/jobsystem.hpp>

namespace mosaic {

namespace {

bool ContainsTypeId(const std::vector<TypeId> &list, TypeId id) noexcept {
  for (const TypeId entry : list) {
    if (entry == id) {
      return true;
    }
  }
  return false;
}

} /* namespace */

Schedule::Schedule(Schedule &&other) noexcept
    : stages_(std::move(other.stages_)), stage_indices_(std::move(other.stage_indices_)),
      compiled_order_(std::move(other.compiled_order_)),
      compiled_(std::exchange(other.compiled_, false)), self_(std::move(other.self_)) {
  if (self_)
    *self_ = this;
}

Schedule &Schedule::operator=(Schedule &&other) noexcept {
  if (this != &other) {
    stages_ = std::move(other.stages_);
    stage_indices_ = std::move(other.stage_indices_);
    compiled_order_ = std::move(other.compiled_order_);
    compiled_ = std::exchange(other.compiled_, false);
    self_ = std::move(other.self_);
    if (self_)
      *self_ = this;
  }
  return *this;
}

VoidResult Schedule::AddStage(std::string_view name, std::span<const std::string_view> before,
                              std::span<const std::string_view> after, StageCadence cadence) {
  if (name.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Stage name cannot be empty"});
  }
  if (stage_indices_.contains(name)) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Duplicate stage name: " + std::string(name)});
  }

  for (const std::string_view dep : before) {
    if (dep.empty()) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument,
                "Stage '" + std::string(name) + "' has empty 'before' dependency"});
    }
  }
  for (const std::string_view dep : after) {
    if (dep.empty()) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument,
                "Stage '" + std::string(name) + "' has empty 'after' dependency"});
    }
  }

  StageEntry entry;
  entry.name = std::string(name);
  entry.cadence = cadence;
  entry.before.reserve(before.size());
  for (const std::string_view dep : before) {
    entry.before.emplace_back(dep);
  }
  entry.after.reserve(after.size());
  for (const std::string_view dep : after) {
    entry.after.emplace_back(dep);
  }

  const std::size_t idx = stages_.size();
  stage_indices_.emplace(entry.name, idx);
  stages_.push_back(std::move(entry));

  compiled_ = false;
  compiled_order_.clear();
  return {};
}

VoidResult Schedule::RemoveStage(std::string_view stage_name) {
  if (stage_name.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Stage name cannot be empty"});
  }
  const auto it = stage_indices_.find(stage_name);
  if (it == stage_indices_.end()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Unknown stage: " + std::string(stage_name)});
  }

  const std::size_t remove_idx = it->second;
  stages_.erase(stages_.begin() + static_cast<std::ptrdiff_t>(remove_idx));
  stage_indices_.clear();
  stage_indices_.reserve(stages_.size());
  for (std::size_t i = 0; i < stages_.size(); ++i) {
    stage_indices_.emplace(stages_[i].name, i);
  }

  compiled_ = false;
  compiled_order_.clear();
  return {};
}

VoidResult Schedule::AddSystem(std::string_view stage_name, std::string_view system_name,
                               SystemFn fn, bool parallel_safe) {
  SystemAccess access;
  access.parallel_safe = parallel_safe;
  return AddSystem(stage_name, system_name, std::move(fn), std::move(access));
}

VoidResult Schedule::AddSystem(std::string_view stage_name, std::string_view system_name,
                               SystemFn fn, SystemAccess access) {
  if (stage_name.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Stage name cannot be empty"});
  }
  if (system_name.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "System name cannot be empty"});
  }
  if (!fn) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "System '" + std::string(system_name) + "' callback cannot be null"});
  }

  const auto it = stage_indices_.find(stage_name);
  if (it == stage_indices_.end()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Unknown stage: " + std::string(stage_name)});
  }

  auto &stage = stages_[it->second];
  for (const auto &existing : stage.systems) {
    if (existing.name == system_name) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Duplicate system '" + std::string(system_name) +
                                                    "' in stage '" + stage.name + "'"});
    }
  }

  stage.systems.push_back(SystemEntry{std::string(system_name), std::move(fn), std::move(access)});
  return {};
}

VoidResult Schedule::RemoveSystem(std::string_view stage_name, std::string_view system_name) {
  if (stage_name.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Stage name cannot be empty"});
  }
  if (system_name.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "System name cannot be empty"});
  }

  const auto it = stage_indices_.find(stage_name);
  if (it == stage_indices_.end()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Unknown stage: " + std::string(stage_name)});
  }

  auto &systems = stages_[it->second].systems;
  for (auto sys_it = systems.begin(); sys_it != systems.end(); ++sys_it) {
    if (sys_it->name == system_name) {
      systems.erase(sys_it);
      return {};
    }
  }

  return std::unexpected(
      Error{ErrorCategory::InvalidArgument, "Unknown system '" + std::string(system_name) +
                                                "' in stage '" + std::string(stage_name) + "'"});
}

VoidResult Schedule::Compile() {
  compiled_ = false;
  compiled_order_.clear();

  const std::size_t n = stages_.size();
  std::vector<std::vector<std::size_t>> adj(n);
  std::vector<std::size_t> in_degree(n, 0);

  for (std::size_t u = 0; u < n; ++u) {
    const auto &stage = stages_[u];

    for (const std::string &target : stage.before) {
      const auto it = stage_indices_.find(target);
      if (it == stage_indices_.end()) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "Stage '" + stage.name + "' references unknown 'before' stage '" + target + "'"});
      }
      adj[u].push_back(it->second);
    }

    for (const std::string &target : stage.after) {
      const auto it = stage_indices_.find(target);
      if (it == stage_indices_.end()) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "Stage '" + stage.name + "' references unknown 'after' stage '" + target + "'"});
      }
      adj[it->second].push_back(u);
    }
  }

  /* Sort and deduplicate adjacency lists for deterministic order and exact
   * in-degrees. */
  for (std::size_t u = 0; u < n; ++u) {
    auto &neighbors = adj[u];
    std::sort(neighbors.begin(), neighbors.end());
    neighbors.erase(std::unique(neighbors.begin(), neighbors.end()), neighbors.end());
    for (const std::size_t v : neighbors) {
      ++in_degree[v];
    }
  }

  /* Min-heap preserves deterministic registration order among ready stages. */
  std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<std::size_t>> ready;
  for (std::size_t i = 0; i < n; ++i) {
    if (in_degree[i] == 0) {
      ready.push(i);
    }
  }

  std::vector<std::size_t> order;
  order.reserve(n);

  while (!ready.empty()) {
    const std::size_t u = ready.top();
    ready.pop();
    order.push_back(u);

    for (const std::size_t v : adj[u]) {
      if (--in_degree[v] == 0) {
        ready.push(v);
      }
    }
  }

  if (order.size() < n) {
    std::vector<std::string> names;
    names.reserve(n);
    for (const auto &s : stages_) {
      names.push_back(s.name);
    }
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        mosaic::detail::DescribeCycle(
            "Schedule cycle detected: ", adj.size(), std::views::iota(std::size_t{0}, adj.size()),
            [&adj](std::size_t u) -> const auto & { return adj[u]; },
            [&names](std::size_t u) -> const auto & { return names[u]; })});
  }

  for (std::size_t u = 0; u < n; ++u) {
    for (const std::size_t v : adj[u]) {
      if (stages_[v].cadence < stages_[u].cadence) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "Stage '" + stages_[v].name + "' cannot run after '" +
                                         stages_[u].name + "', which has a later cadence"});
      }
    }
  }
  /* Edges never point to an earlier cadence, so grouping keeps the order valid. */
  std::ranges::stable_sort(order, {}, [this](std::size_t i) { return stages_[i].cadence; });

  compiled_order_ = std::move(order);
  compiled_ = true;
  return {};
}

bool Schedule::HasConflict(const SystemAccess &a, const SystemAccess &b) noexcept {
  for (const TypeId w : a.writes) {
    if (ContainsTypeId(b.writes, w) || ContainsTypeId(b.reads, w)) {
      return true;
    }
  }
  for (const TypeId w : b.writes) {
    if (ContainsTypeId(a.reads, w)) {
      return true;
    }
  }
  return false;
}

VoidResult Schedule::RunStageEntry(StageEntry &stage, App &app) {
  const std::size_t count = stage.systems.size();
  std::size_t i = 0;
  while (i < count) {
    if (!stage.systems[i].access.parallel_safe) {
      VoidResult res = stage.systems[i].fn(app);
      if (!res) {
        return res;
      }
      ++i;
      continue;
    }

    /* Accumulate the largest conflict-free contiguous batch of parallel-safe
       systems, respecting declared read/write and write/write hazards. */
    const std::size_t batch_begin = i;
    ++i;
    while (i < count && stage.systems[i].access.parallel_safe) {
      bool conflicts = false;
      for (std::size_t prev = batch_begin; prev < i; ++prev) {
        if (HasConflict(stage.systems[prev].access, stage.systems[i].access)) {
          conflicts = true;
          break;
        }
      }
      if (conflicts) {
        break;
      }
      ++i;
    }

    const std::size_t batch_len = i - batch_begin;
    if (batch_len == 1u || !app.ParallelEnabled() || jobsystem::GetWorkerCount() == 0u) {
      for (std::size_t k = batch_begin; k < i; ++k) {
        VoidResult res = stage.systems[k].fn(app);
        if (!res) {
          return res;
        }
      }
      continue;
    }

    MOSAIC_ASSERT(batch_len <= U32_MAX, "Parallel system batch exceeds u32");
    std::vector<VoidResult> results(batch_len);
    jobsystem::ParallelFor(0u, static_cast<u32>(batch_len), 1u,
                           [&results, &stage, &app, batch_begin](u32 local_idx) {
                             results[local_idx] = stage.systems[batch_begin + local_idx].fn(app);
                           });
    for (std::size_t k = 0; k < batch_len; ++k) {
      if (!results[k]) {
        return results[k];
      }
    }
  }
  return {};
}

VoidResult Schedule::RunAll(App &app) {
  if (!compiled_) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Schedule is not compiled"});
  }
  for (const std::size_t idx : compiled_order_) {
    MOSAIC_TRY(RunStageEntry(stages_[idx], app));
  }
  return {};
}

VoidResult Schedule::Run(App &app, StageCadence cadence) {
  if (!compiled_) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Schedule is not compiled"});
  }
  for (const std::size_t idx : compiled_order_) {
    if (stages_[idx].cadence == cadence) {
      MOSAIC_TRY(RunStageEntry(stages_[idx], app));
    }
  }
  return {};
}

std::vector<std::string> Schedule::CompiledOrder() const {
  std::vector<std::string> result;
  if (!compiled_) {
    return result;
  }
  result.reserve(compiled_order_.size());
  for (const std::size_t idx : compiled_order_) {
    result.push_back(stages_[idx].name);
  }
  return result;
}

ScopedScheduleAttachment::ScopedScheduleAttachment(ScopedScheduleAttachment &&other) noexcept
    : schedule_(std::move(other.schedule_)), systems_(std::exchange(other.systems_, {})) {}

ScopedScheduleAttachment &
ScopedScheduleAttachment::operator=(ScopedScheduleAttachment &&other) noexcept {
  if (this != &other) {
    Release();
    schedule_ = std::move(other.schedule_);
    systems_ = std::exchange(other.systems_, {});
  }
  return *this;
}

VoidResult ScopedScheduleAttachment::AddSystem(std::string_view stage, std::string_view name,
                                               Schedule::SystemFn fn, SystemAccess access) {
  const std::shared_ptr<Schedule *> schedule = schedule_.lock();
  if (!schedule) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "Attachment for system '" + std::string(name) + "' has no live schedule"});
  }
  MOSAIC_TRY((*schedule)->AddSystem(stage, name, std::move(fn), std::move(access)));
  systems_.emplace_back(stage, name);
  return {};
}

void ScopedScheduleAttachment::Release() noexcept {
  if (const std::shared_ptr<Schedule *> schedule = schedule_.lock()) {
    /* A system whose stage was removed is already gone. */
    for (const auto &[stage, name] : systems_)
      (void)(*schedule)->RemoveSystem(stage, name);
  }
  systems_.clear();
}

VoidResult RegisterRealtimeStages(Schedule &schedule) {
  struct StageDef {
    std::string_view name;
    StageCadence cadence;
  };
  constexpr std::array<StageDef, 7> kStages{{
      {"Input", StageCadence::FrameBegin},
      {"PreUpdate", StageCadence::Fixed},
      {"Physics", StageCadence::Fixed},
      {"Update", StageCadence::Fixed},
      {"FrameUpdate", StageCadence::Frame},
      {"Render", StageCadence::Render},
      {"Present", StageCadence::Render},
  }};
  for (std::size_t i = 0; i < kStages.size(); ++i) {
    if (schedule.HasStage(kStages[i].name))
      continue;
    std::span<const std::string_view> after;
    if (i > 0)
      after = {&kStages[i - 1].name, 1u};
    MOSAIC_TRY(schedule.AddStage(kStages[i].name, {}, after, kStages[i].cadence));
  }
  return {};
}

} /* namespace mosaic */
