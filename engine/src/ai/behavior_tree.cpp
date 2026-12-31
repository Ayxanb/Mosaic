#include <mosaic/ai/behavior_tree.hpp>

#include <algorithm>
#include <array>
#include <cmath>

#include "ai_log.hpp"

namespace mosaic::ai {

namespace {

struct ScoredCandidate {
  u32 child = 0u;
  u32 order = 0u;
  f32 score = 0.0f;
};

/* The child of node `i` that was running when the node was last ticked, or U32_MAX. */
[[nodiscard]] u32 RunningChild(const BtContext &ctx, u32 i) {
  return ctx.blackboard ? ctx.blackboard->GetNodeMemory(i, U32_MAX) : U32_MAX;
}

void SetRunningChild(BtContext &ctx, u32 i, u32 child) {
  if (!ctx.blackboard)
    return;
  if (child == U32_MAX)
    ctx.blackboard->ClearNodeMemory(i);
  else
    ctx.blackboard->SetNodeMemory(i, child);
}

void AbortSubtree(const std::vector<BtNode> &nodes, u32 i, BtContext &ctx, u32 depth = 0u) {
  if (i >= nodes.size() || depth >= 128u)
    return;
  const BtNode &n = nodes[i];
  switch (n.kind) {
  case BtNodeKind::Selector:
  case BtNodeKind::UtilitySelector:
  case BtNodeKind::Sequence: {
    const u32 active = RunningChild(ctx, i);
    SetRunningChild(ctx, i, U32_MAX);
    AbortSubtree(nodes, active, ctx, depth + 1u);
    break;
  }

  case BtNodeKind::Parallel:
    for (u32 c : n.children) {
      if (ctx.blackboard)
        ctx.blackboard->SetChildRunning(c, false);
      AbortSubtree(nodes, c, ctx, depth + 1u);
    }
    break;

  case BtNodeKind::Inverter:
  case BtNodeKind::Succeeder:
  case BtNodeKind::Repeater:
  case BtNodeKind::UtilityOption:
    if (!n.children.empty())
      AbortSubtree(nodes, n.children[0], ctx, depth + 1u);
    break;

  case BtNodeKind::Action:
  case BtNodeKind::Condition:
    break;
  }

  if (n.on_abort)
    n.on_abort(ctx);
}

BtStatus TickNode(const std::vector<BtNode> &nodes, u32 i, BtContext &ctx, u32 depth = 0) {
  if (i >= nodes.size() || depth >= 128u)
    return BtStatus::Failure;
  const BtNode &n = nodes[i];
  switch (n.kind) {
  case BtNodeKind::Action:
    return n.action ? n.action(ctx) : BtStatus::Failure;

  case BtNodeKind::Condition:
    return (n.condition && n.condition(ctx)) ? BtStatus::Success : BtStatus::Failure;

  case BtNodeKind::Sequence:
  case BtNodeKind::Selector: {
    /* A sequence goes on past each success, a selector past each failure. */
    const BtStatus go_on = n.kind == BtNodeKind::Sequence ? BtStatus::Success : BtStatus::Failure;
    const u32 prev_running = RunningChild(ctx, i);
    bool prev_ticked = false;
    for (u32 c : n.children) {
      const BtStatus s = TickNode(nodes, c, ctx, depth + 1);
      prev_ticked |= c == prev_running;
      if (s == go_on)
        continue;
      if (!prev_ticked)
        AbortSubtree(nodes, prev_running, ctx, depth + 1);
      SetRunningChild(ctx, i, s == BtStatus::Running ? c : U32_MAX);
      return s;
    }
    SetRunningChild(ctx, i, U32_MAX);
    return go_on;
  }

  case BtNodeKind::Parallel: {
    bool any_running = false;
    u64 running_mask = 0ull;
    std::vector<u32> running_overflow;
    for (std::size_t ci = 0u; ci < n.children.size(); ++ci) {
      const u32 c = n.children[ci];
      const BtStatus s = TickNode(nodes, c, ctx, depth + 1);
      if (ctx.blackboard)
        ctx.blackboard->SetChildRunning(c, s == BtStatus::Running);
      if (s == BtStatus::Failure) {
        for (std::size_t j = 0u; j < ci && j < 64u; ++j) {
          if ((running_mask & (1ull << j)) != 0ull)
            AbortSubtree(nodes, n.children[j], ctx, depth + 1);
        }
        for (u32 rc : running_overflow)
          AbortSubtree(nodes, rc, ctx, depth + 1);
        if (ctx.blackboard) {
          for (std::size_t j = 0u; j < n.children.size(); ++j) {
            /* Later children were not ticked, but may run since an earlier tick. */
            if (j > ci && ctx.blackboard->IsChildRunning(n.children[j]))
              AbortSubtree(nodes, n.children[j], ctx, depth + 1);
            ctx.blackboard->SetChildRunning(n.children[j], false);
          }
        }
        return BtStatus::Failure;
      }
      if (s == BtStatus::Running) {
        any_running = true;
        if (ci < 64u)
          running_mask |= (1ull << ci);
        else
          running_overflow.push_back(c);
      }
    }
    return any_running ? BtStatus::Running : BtStatus::Success;
  }

  case BtNodeKind::Inverter: {
    if (n.children.empty())
      return BtStatus::Failure;
    const BtStatus s = TickNode(nodes, n.children[0], ctx, depth + 1);
    if (s == BtStatus::Success)
      return BtStatus::Failure;
    if (s == BtStatus::Failure)
      return BtStatus::Success;
    return BtStatus::Running;
  }

  case BtNodeKind::Succeeder: {
    if (n.children.empty())
      return BtStatus::Success;
    const BtStatus s = TickNode(nodes, n.children[0], ctx, depth + 1);
    return s == BtStatus::Running ? BtStatus::Running : BtStatus::Success;
  }

  case BtNodeKind::Repeater:
    if (!n.children.empty())
      TickNode(nodes, n.children[0], ctx, depth + 1);
    return BtStatus::Running;

  case BtNodeKind::UtilityOption:
    if (n.children.empty())
      return BtStatus::Failure;
    return TickNode(nodes, n.children[0], ctx, depth + 1);

  case BtNodeKind::UtilitySelector: {
    if (n.children.empty())
      return BtStatus::Failure;

    const u32 active_child = RunningChild(ctx, i);

    std::array<ScoredCandidate, 32> inline_candidates;
    std::vector<ScoredCandidate> heap_candidates;
    ScoredCandidate *const begin = [&] {
      if (n.children.size() <= inline_candidates.size())
        return inline_candidates.data();
      heap_candidates.resize(n.children.size());
      return heap_candidates.data();
    }();
    ScoredCandidate *end = begin;

    for (u32 order = 0u; order < static_cast<u32>(n.children.size()); ++order) {
      const u32 c = n.children[order];
      if (c >= nodes.size())
        return BtStatus::Failure;
      const BtNode &cn = nodes[c];
      if (cn.kind == BtNodeKind::UtilityOption) {
        f32 score = cn.scorer ? cn.scorer(ctx) : 0.0f;
        if (!std::isfinite(score) || score <= cn.min_score)
          continue;
        if (c == active_child && cn.hysteresis_bonus > 0.0f)
          score += cn.hysteresis_bonus;
        *end++ = {c, order, score};
      } else {
        /* Bare fallback child inside UtilitySelector receives neutral 0.0
         * score. */
        *end++ = {c, order, 0.0f};
      }
    }

    std::sort(begin, end, [](const ScoredCandidate &a, const ScoredCandidate &b) {
      return a.score != b.score ? a.score > b.score : a.order < b.order;
    });

    bool active_ticked = false;
    for (const ScoredCandidate *it = begin; it != end; ++it) {
      const BtStatus s = TickNode(nodes, it->child, ctx, depth + 1);
      active_ticked |= it->child == active_child;
      if (s == BtStatus::Failure)
        continue;
      if (!active_ticked)
        AbortSubtree(nodes, active_child, ctx, depth + 1);
      SetRunningChild(ctx, i, s == BtStatus::Running ? it->child : U32_MAX);
      return s;
    }

    AbortSubtree(nodes, active_child, ctx, depth + 1);
    SetRunningChild(ctx, i, U32_MAX);
    return BtStatus::Failure;
  }
  }
  return BtStatus::Failure;
}

} /* anonymous namespace */

BtStatus BehaviorTree::Tick(BtContext &ctx) const { return TickNode(nodes, root, ctx); }

void BehaviorTree::Abort(BtContext &ctx) const { AbortSubtree(nodes, root, ctx); }

BtNode &BehaviorTreeBuilder::Emit(BtNodeKind kind) {
  const u32 idx = static_cast<u32>(nodes_.size());
  nodes_.push_back(BtNode{});
  nodes_[idx].kind = kind;
  if (!open_.empty())
    nodes_[open_.back()].children.push_back(idx);
  return nodes_[idx];
}

BehaviorTreeBuilder &BehaviorTreeBuilder::Push(BtNodeKind kind) {
  const u32 idx = static_cast<u32>(nodes_.size());
  Emit(kind);
  open_.push_back(idx);
  return *this;
}

BehaviorTreeBuilder &BehaviorTreeBuilder::End() {
  if (!open_.empty())
    open_.pop_back();
  return *this;
}

BehaviorTree BehaviorTreeBuilder::Build() {
  if (!open_.empty()) {
    MOSAIC_LOG_WARN(logcat::LogAI,
                    "Behavior tree built with {} unclosed Push() block(s); closing them",
                    open_.size());
    open_.clear();
  }
  BehaviorTree t;
  t.nodes = std::move(nodes_);
  t.root = t.nodes.empty() ? U32_MAX : 0u;
  return t;
}

} /* namespace mosaic::ai */
