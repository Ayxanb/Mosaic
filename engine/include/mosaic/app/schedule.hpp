#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/type_id.hpp>

namespace mosaic {

class App;

/// How often a stage runs under RuntimeHost, in the order the host runs them: FrameBegin once
/// before the fixed substeps, Fixed once per substep, Frame once after the substeps with the
/// interpolation alpha set, and Render once after on_update. App::StepFixed() runs every stage
/// once, in the same order.
enum class StageCadence : u8 { FrameBegin, Fixed, Frame, Render };

/// Concurrency metadata for a system. When the App has workers, a contiguous run of parallel_safe
/// systems in one stage executes concurrently as long as no two declare a read/write or write/write
/// overlap on a TypeId. Undeclared accesses are not detected.
struct SystemAccess {
  bool parallel_safe = false;
  std::vector<TypeId> reads;
  std::vector<TypeId> writes;
};

/// Named stages in dependency order, each holding systems that run in registration order.
///
/// Not thread-safe, and systems must not add or remove stages or systems while it is running.
class MOSAIC_APP_API Schedule {
public:
  using SystemFn = std::function<VoidResult(App &)>;

  Schedule() : self_(std::make_shared<Schedule *>(this)) {}
  Schedule(const Schedule &) = delete;
  Schedule &operator=(const Schedule &) = delete;
  Schedule(Schedule &&other) noexcept;
  Schedule &operator=(Schedule &&other) noexcept;
  ~Schedule() = default;

  /// Adds a stage that must run before the stages named in `before` and after those in `after`; the
  /// named stages may be added later. Fails with InvalidArgument on an empty or duplicate name.
  /// Invalidates the compiled order.
  [[nodiscard]] VoidResult AddStage(std::string_view name,
                                    std::span<const std::string_view> before = {},
                                    std::span<const std::string_view> after = {},
                                    StageCadence cadence = StageCadence::Fixed);
  /// Removes a stage with its systems and invalidates the compiled order. Fails with
  /// InvalidArgument when unknown. Stages that still name it make Compile() fail.
  [[nodiscard]] VoidResult RemoveStage(std::string_view stage_name);

  /// Appends a system to an existing stage without recompiling. Fails with InvalidArgument on an
  /// empty name, a null callback, an unknown stage or a name already used in that stage.
  [[nodiscard]] VoidResult AddSystem(std::string_view stage_name, std::string_view system_name,
                                     SystemFn fn, bool parallel_safe = false);
  [[nodiscard]] VoidResult AddSystem(std::string_view stage_name, std::string_view system_name,
                                     SystemFn fn, SystemAccess access);
  /// Fails with InvalidArgument when the stage or system is unknown.
  [[nodiscard]] VoidResult RemoveSystem(std::string_view stage_name, std::string_view system_name);

  /// Orders the stages; unrelated stages are ordered by cadence, then registration. Fails with
  /// InvalidArgument on a cycle, an unknown dependency, or a stage that must follow one of a later
  /// cadence.
  [[nodiscard]] VoidResult Compile();
  /// Runs every stage once in compiled order, stopping at the first failing system; a parallel
  /// batch finishes and reports its first failure in registration order. Fails with InvalidArgument
  /// when not compiled.
  [[nodiscard]] VoidResult RunAll(App &app);
  /// RunAll() restricted to the stages of one cadence.
  [[nodiscard]] VoidResult Run(App &app, StageCadence cadence);

  /// Stage names in execution order; empty when not compiled.
  [[nodiscard]] std::vector<std::string> CompiledOrder() const;
  [[nodiscard]] bool IsCompiled() const noexcept { return compiled_; }
  [[nodiscard]] std::size_t StageCount() const noexcept { return stages_.size(); }
  [[nodiscard]] bool HasStage(std::string_view name) const noexcept {
    return stage_indices_.contains(name);
  }

private:
  friend class ScopedScheduleAttachment;

  struct SystemEntry {
    std::string name;
    SystemFn fn;
    SystemAccess access;
  };

  struct StageEntry {
    std::string name;
    std::vector<std::string> before;
    std::vector<std::string> after;
    std::vector<SystemEntry> systems;
    StageCadence cadence = StageCadence::Fixed;
  };

  static bool HasConflict(const SystemAccess &a, const SystemAccess &b) noexcept;
  [[nodiscard]] static VoidResult RunStageEntry(StageEntry &stage, App &app);

  std::vector<StageEntry> stages_;
  std::unordered_map<std::string, std::size_t, base::TransparentStringHash,
                     base::TransparentStringEqual>
      stage_indices_;
  std::vector<std::size_t> compiled_order_;
  bool compiled_ = false;
  // Tracks this object across moves and expires with it, so an attachment can
  // outlive its schedule.
  std::shared_ptr<Schedule *> self_;
};

/// Owns a set of systems on a Schedule and removes them on destruction. Safe to destroy after the
/// schedule (or the App holding it) is gone, and follows the schedule when it moves.
class MOSAIC_APP_API ScopedScheduleAttachment {
public:
  ScopedScheduleAttachment() = default;
  explicit ScopedScheduleAttachment(Schedule &schedule) noexcept : schedule_(schedule.self_) {}
  ScopedScheduleAttachment(const ScopedScheduleAttachment &) = delete;
  ScopedScheduleAttachment &operator=(const ScopedScheduleAttachment &) = delete;
  ScopedScheduleAttachment(ScopedScheduleAttachment &&other) noexcept;
  ScopedScheduleAttachment &operator=(ScopedScheduleAttachment &&other) noexcept;
  ~ScopedScheduleAttachment() { Release(); }

  /// Like Schedule::AddSystem(), and additionally fails when there is no live schedule.
  [[nodiscard]] VoidResult AddSystem(std::string_view stage, std::string_view name,
                                     Schedule::SystemFn fn, SystemAccess access = {});
  /// Removes the owned systems that still exist.
  void Release() noexcept;
  /// True while the schedule is alive and holds systems of this attachment.
  [[nodiscard]] bool IsAttached() const noexcept {
    return !systems_.empty() && !schedule_.expired();
  }

private:
  std::weak_ptr<Schedule *> schedule_;
  std::vector<std::pair<std::string, std::string>> systems_; // stage, system
};

/// Adds any missing standard stage: Input (FrameBegin); PreUpdate, Physics, Update (Fixed);
/// FrameUpdate (Frame); Render, Present (Render). Each added stage runs after its predecessor in
/// that list.
[[nodiscard]] MOSAIC_APP_API VoidResult RegisterRealtimeStages(Schedule &schedule);

} // namespace mosaic
