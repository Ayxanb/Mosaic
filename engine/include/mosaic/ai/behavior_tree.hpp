#pragma once

// Shared immutable behavior trees with per-agent blackboards, preemption
// OnAbort hooks, and utility selection.

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include <glm/vec3.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/inplace_function.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/ecs/world.hpp>

namespace mosaic::ecs {
class CommandBuffer;
} // namespace mosaic::ecs

namespace mosaic::ai {

enum class BtStatus : u8 { Running, Success, Failure };

/// What leaves, conditions and scorers get for one agent. `commands` is null when a tree is ticked
/// without a command buffer.
struct BtContext {
  ecs::World *world = nullptr;
  ecs::Entity entity{};
  struct Blackboard *blackboard = nullptr;
  f32 dt = 0.0f;
  ecs::CommandBuffer *commands = nullptr;
};

/// Per-agent values keyed by name, plus the running-branch memory that lets a shared tree
/// stay immutable. Use one per agent and tree.
struct Blackboard {
  using Value = std::variant<f32, i32, u64, bool, glm::vec3, ecs::Entity, void *>;

  template <typename T> void Set(std::string_view key, T value) {
    if (const auto it = values_.find(key); it != values_.end())
      it->second = Value(std::move(value));
    else
      values_.emplace(key, Value(std::move(value)));
  }

  /// Returns `fallback` when the key is missing or holds another type.
  template <typename T> [[nodiscard]] T Get(std::string_view key, T fallback = {}) const {
    if (auto it = values_.find(key); it != values_.end())
      if (const T *p = std::get_if<T>(&it->second))
        return *p;
    return fallback;
  }

  [[nodiscard]] bool Has(std::string_view key) const { return values_.find(key) != values_.end(); }

  /// Every value by its key, in no order.
  [[nodiscard]] const base::StringMap<Value> &Values() const noexcept { return values_; }

  void SetNodeMemory(u32 node_id, u32 value) { node_memory_[node_id] = value; }

  [[nodiscard]] u32 GetNodeMemory(u32 node_id, u32 fallback = U32_MAX) const {
    if (const auto it = node_memory_.find(node_id); it != node_memory_.end())
      return it->second;
    return fallback;
  }

  void ClearNodeMemory(u32 node_id) { node_memory_.erase(node_id); }

  void SetChildRunning(u32 node_id, bool running) {
    if (running)
      running_children_.insert(node_id);
    else
      running_children_.erase(node_id);
  }

  /// Whether a child of a Parallel was Running when it was last ticked.
  [[nodiscard]] bool IsChildRunning(u32 node_id) const {
    return running_children_.contains(node_id);
  }

  void Clear() {
    values_.clear();
    node_memory_.clear();
    running_children_.clear();
  }

private:
  base::StringMap<Value> values_;
  std::unordered_map<u32, u32> node_memory_;
  std::unordered_set<u32> running_children_;
};

enum class BtNodeKind : u8 {
  Sequence,
  Selector,
  Parallel,
  Inverter,
  Succeeder,
  Repeater,
  Action,
  Condition,
  UtilitySelector,
  UtilityOption,
};

using BtAction = InplaceFunction<BtStatus(BtContext &)>;
using BtCondition = InplaceFunction<bool(BtContext &)>;
using BtScorer = InplaceFunction<f32(BtContext &)>;
using BtAbort = InplaceFunction<void(BtContext &)>;

struct BtNode {
  BtNodeKind kind = BtNodeKind::Sequence;
  std::vector<u32> children;
  BtAction action;
  BtCondition condition;
  BtScorer scorer;
  BtAbort on_abort;
  f32 hysteresis_bonus = 0.0f;
  f32 min_score = 0.0f;
  std::string name; ///< For tools; may be empty.
};

/// Immutable once built and shareable between agents. Composites are reactive: every tick evaluates
/// children from the first again, so earlier conditions can preempt a running branch. Selector
/// stops at the first non-failure, Sequence at the first non-success; Parallel ticks all children,
/// fails on the first failure and succeeds when all do; Repeater ticks its child once per tick and
/// stays Running. Nesting beyond 128 fails.
struct BehaviorTree {
  std::vector<BtNode> nodes;
  u32 root = U32_MAX;

  /// Evaluates from the root; Failure for an empty tree. When a running branch is preempted its
  /// on_abort hooks run, which needs ctx.blackboard. Under a Parallel every child is aborted,
  /// running or not.
  MOSAIC_AI_API BtStatus Tick(BtContext &ctx) const;

  /// Aborts the running branches, then runs the root's own on_abort, even if nothing was running.
  MOSAIC_AI_API void Abort(BtContext &ctx) const;
};

/// Sequence, Selector, Parallel, UtilitySelector, the decorators and Option open a parent that
/// End() closes; Action and Condition add leaves. Decorators and options use their first child
/// only.
struct BehaviorTreeBuilder {
  BehaviorTreeBuilder &Sequence() { return Push(BtNodeKind::Sequence); }
  BehaviorTreeBuilder &Selector() { return Push(BtNodeKind::Selector); }
  BehaviorTreeBuilder &Parallel() { return Push(BtNodeKind::Parallel); }
  BehaviorTreeBuilder &UtilitySelector() { return Push(BtNodeKind::UtilitySelector); }
  BehaviorTreeBuilder &Inverter() { return Push(BtNodeKind::Inverter); }
  BehaviorTreeBuilder &Succeeder() { return Push(BtNodeKind::Succeeder); }
  BehaviorTreeBuilder &Repeater() { return Push(BtNodeKind::Repeater); }

  /// A UtilitySelector child. Options scoring `min_score` or less, or non-finite, are skipped; the
  /// rest are tried best first until one does not fail. The running option gets `hysteresis_bonus`
  /// added. Other kinds of child score 0.
  template <typename F>
  BehaviorTreeBuilder &Option(F &&scorer_fn, f32 hysteresis_bonus = 0.0f, f32 min_score = 0.0f) {
    Push(BtNodeKind::UtilityOption);
    BtNode &node = nodes_[open_.back()];
    node.scorer = BtScorer(std::forward<F>(scorer_fn));
    node.hysteresis_bonus = hysteresis_bonus;
    node.min_score = min_score;
    return *this;
  }

  template <typename F> BehaviorTreeBuilder &Action(F &&fn) {
    Emit(BtNodeKind::Action).action = BtAction(std::forward<F>(fn));
    return *this;
  }

  template <typename F, typename AbortF> BehaviorTreeBuilder &Action(F &&fn, AbortF &&abort_fn) {
    BtNode &node = Emit(BtNodeKind::Action);
    node.action = BtAction(std::forward<F>(fn));
    node.on_abort = BtAbort(std::forward<AbortF>(abort_fn));
    return *this;
  }

  /// Sets the hook on the node added last.
  template <typename AbortF> BehaviorTreeBuilder &OnAbort(AbortF &&abort_fn) {
    if (!nodes_.empty())
      nodes_.back().on_abort = BtAbort(std::forward<AbortF>(abort_fn));
    return *this;
  }

  /// Names the node added last.
  BehaviorTreeBuilder &Name(std::string name) {
    if (!nodes_.empty())
      nodes_.back().name = std::move(name);
    return *this;
  }

  template <typename F> BehaviorTreeBuilder &Condition(F &&fn) {
    Emit(BtNodeKind::Condition).condition = BtCondition(std::forward<F>(fn));
    return *this;
  }

  MOSAIC_AI_API BehaviorTreeBuilder &End();
  /// Moves the nodes out, closing any open parents with a warning.
  [[nodiscard]] MOSAIC_AI_API BehaviorTree Build();

private:
  MOSAIC_AI_API BehaviorTreeBuilder &Push(BtNodeKind kind);
  MOSAIC_AI_API BtNode &Emit(BtNodeKind kind);

  std::vector<BtNode> nodes_;
  std::vector<u32> open_;
};

/// Runtime-only: the shared tree plus this agent's state. Removing it does not call Abort.
struct BehaviorTreeComponent {
  std::shared_ptr<BehaviorTree> tree;
  Blackboard blackboard;
};

} // namespace mosaic::ai
