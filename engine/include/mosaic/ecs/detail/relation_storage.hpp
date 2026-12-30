#pragma once

// Out-of-table (DontFragment) directed entity-to-entity relation storage.
// Maintains bidirectional adjacency (source -> targets, target -> sources)
// per RelationId, stores full generational Entity ownership per slot to
// prevent ABA mismatches on recycled indices, and automatically strips both
// outgoing and incoming edges whenever an entity is destroyed.

#include <algorithm>
#include <span>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/entity.hpp>
#include <mosaic/ecs/relations.hpp>

namespace mosaic::ecs::detail {

class RelationStorage {
public:
  void Add(RelationId rel, Entity source, Entity target) {
    if (!source.IsValid() || !target.IsValid())
      return;
    if (rel >= tables_.size())
      tables_.resize(static_cast<size_t>(rel) + 1u);
    RelationTable &t = tables_[rel];

    const u32 needed = std::max(source.index, target.index) + 1u;
    if (t.outgoing.size() < needed)
      t.outgoing.resize(needed);
    if (t.incoming.size() < needed)
      t.incoming.resize(needed);

    Slot &out_slot = t.outgoing[source.index];
    if (out_slot.owner.IsValid() && out_slot.owner != source)
      ScrubOutgoingSlot(t, out_slot);
    out_slot.owner = source;

    Slot &in_slot = t.incoming[target.index];
    if (in_slot.owner.IsValid() && in_slot.owner != target)
      ScrubIncomingSlot(t, in_slot);
    in_slot.owner = target;

    if (std::find(out_slot.peers.begin(), out_slot.peers.end(), target) != out_slot.peers.end())
      return;
    out_slot.peers.push_back(target);
    in_slot.peers.push_back(source);
  }

  void Remove(RelationId rel, Entity source, Entity target) noexcept {
    if (!source.IsValid() || !target.IsValid())
      return;
    if (rel >= tables_.size())
      return;
    RelationTable &t = tables_[rel];
    if (source.index >= t.outgoing.size() || target.index >= t.incoming.size())
      return;

    Slot &out_slot = t.outgoing[source.index];
    if (out_slot.owner != source)
      return;

    auto &outs = out_slot.peers;
    if (const auto it = std::find(outs.begin(), outs.end(), target); it != outs.end()) {
      *it = outs.back();
      outs.pop_back();
      if (outs.empty())
        out_slot.owner = InvalidEntity;

      Slot &in_slot = t.incoming[target.index];
      if (in_slot.owner == target) {
        auto &ins = in_slot.peers;
        if (const auto in_it = std::find(ins.begin(), ins.end(), source); in_it != ins.end()) {
          *in_it = ins.back();
          ins.pop_back();
        }
        if (ins.empty())
          in_slot.owner = InvalidEntity;
      }
    }
  }

  [[nodiscard]] bool Has(RelationId rel, Entity source, Entity target) const noexcept {
    if (!source.IsValid() || !target.IsValid())
      return false;
    if (rel >= tables_.size())
      return false;
    const RelationTable &t = tables_[rel];
    if (source.index >= t.outgoing.size())
      return false;
    const Slot &out_slot = t.outgoing[source.index];
    if (out_slot.owner != source)
      return false;
    return std::find(out_slot.peers.begin(), out_slot.peers.end(), target) != out_slot.peers.end();
  }

  [[nodiscard]] std::span<const Entity> Targets(RelationId rel, Entity source) const noexcept {
    if (!source.IsValid() || rel >= tables_.size())
      return {};
    const RelationTable &t = tables_[rel];
    if (source.index >= t.outgoing.size())
      return {};
    const Slot &out_slot = t.outgoing[source.index];
    if (out_slot.owner != source)
      return {};
    return out_slot.peers;
  }

  [[nodiscard]] std::span<const Entity> Sources(RelationId rel, Entity target) const noexcept {
    if (!target.IsValid() || rel >= tables_.size())
      return {};
    const RelationTable &t = tables_[rel];
    if (target.index >= t.incoming.size())
      return {};
    const Slot &in_slot = t.incoming[target.index];
    if (in_slot.owner != target)
      return {};
    return in_slot.peers;
  }

  /// Cleans up all outgoing and incoming edges referencing `entity` (matching
  /// both index and generation).
  void RemoveEntity(Entity entity) noexcept {
    if (!entity.IsValid())
      return;
    for (RelationTable &t : tables_) {
      if (entity.index < t.outgoing.size() && t.outgoing[entity.index].owner == entity) {
        ScrubOutgoingSlot(t, t.outgoing[entity.index]);
      }
      if (entity.index < t.incoming.size() && t.incoming[entity.index].owner == entity) {
        ScrubIncomingSlot(t, t.incoming[entity.index]);
      }
    }
  }

  void Clear() noexcept { tables_.clear(); }

  /// Adds every edge of `source`; `moved` holds the entity here for each entity index there.
  void AddAllFrom(const RelationStorage &source, std::span<const Entity> moved) {
    for (size_t rel = 0u; rel < source.tables_.size(); ++rel) {
      for (const Slot &slot : source.tables_[rel].outgoing) {
        if (!slot.owner.IsValid())
          continue;
        for (const Entity target : slot.peers)
          Add(static_cast<RelationId>(rel), moved[slot.owner.index], moved[target.index]);
      }
    }
  }

  [[nodiscard]] RelationStorage Clone() const { return *this; }

private:
  struct Slot {
    Entity owner = InvalidEntity;
    std::vector<Entity> peers;
  };

  struct RelationTable {
    std::vector<Slot> outgoing;
    std::vector<Slot> incoming;
  };

  static void ScrubOutgoingSlot(RelationTable &t, Slot &out_slot) noexcept {
    const Entity owner = out_slot.owner;
    for (const Entity target : out_slot.peers) {
      if (target.index < t.incoming.size() && t.incoming[target.index].owner == target) {
        auto &ins = t.incoming[target.index].peers;
        std::erase(ins, owner);
        if (ins.empty())
          t.incoming[target.index].owner = InvalidEntity;
      }
    }
    if (!out_slot.peers.empty()) {
      out_slot.peers.clear();
    }
    out_slot.owner = InvalidEntity;
  }

  static void ScrubIncomingSlot(RelationTable &t, Slot &in_slot) noexcept {
    const Entity owner = in_slot.owner;
    for (const Entity source : in_slot.peers) {
      if (source.index < t.outgoing.size() && t.outgoing[source.index].owner == source) {
        auto &outs = t.outgoing[source.index].peers;
        std::erase(outs, owner);
        if (outs.empty())
          t.outgoing[source.index].owner = InvalidEntity;
      }
    }
    if (!in_slot.peers.empty()) {
      in_slot.peers.clear();
    }
    in_slot.owner = InvalidEntity;
  }

  std::vector<RelationTable> tables_;
};

} // namespace mosaic::ecs::detail
