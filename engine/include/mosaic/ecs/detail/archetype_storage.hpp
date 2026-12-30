#pragma once

// Hybrid ECS Archetype Table storage: manages the archetype graph, entity row
// locations, per-world ComponentTypeInfo table, inverted component->archetypes
// index, single-transition batch spawn, and hot-reload component teardown.

#include <algorithm>
#include <array>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/detail/archetype.hpp>
#include <mosaic/ecs/entity.hpp>

namespace mosaic::ecs::detail {

struct EntityRecord {
  u32 archetype_id = 0u;
  u32 row = U32_MAX; // U32_MAX when entity is not attached
};

struct ArchetypeColumnRef {
  u32 archetype_id = 0u;
  u32 column_index = 0u;
};

class ArchetypeStorage {
public:
  ArchetypeStorage() { InitEmptyArchetype(); }
  ArchetypeStorage(const ArchetypeStorage &) = delete;
  ArchetypeStorage &operator=(const ArchetypeStorage &) = delete;
  ArchetypeStorage(ArchetypeStorage &&) noexcept = default;
  ArchetypeStorage &operator=(ArchetypeStorage &&) noexcept = default;

  /// Records how to store T. An id that already stands for a type of another layout is fatal, here
  /// and in RegisterTypeInfo.
  template <typename T> void EnsureTypeInfo(ComponentId id) {
    EnsureComponentSlot(id);
    if (!type_infos_[id].IsValid())
      type_infos_[id] = MakeComponentTypeInfo<T>(id);
    CheckLayout(id, sizeof(T), alignof(T));
  }

  void RegisterTypeInfo(const ComponentTypeInfo &info) {
    EnsureComponentSlot(info.id);
    if (!type_infos_[info.id].IsValid())
      type_infos_[info.id] = info;
    CheckLayout(info.id, info.size, info.align);
  }

  [[nodiscard]] bool HasTypeInfo(ComponentId id) const noexcept {
    return id < type_infos_.size() && type_infos_[id].IsValid();
  }

  /// Places a freshly created entity into the empty archetype (id 0).
  void AttachEntity(Entity e) {
    if (e.index >= records_.size())
      records_.resize(static_cast<size_t>(e.index) + 1u);
    Archetype &empty_arch = archetypes_[0];
    const u32 row = empty_arch.Count();
    empty_arch.entities.push_back(e);
    records_[e.index] = EntityRecord{.archetype_id = 0u, .row = row};
  }

  /// Removes an entity from its current archetype and destroys all its archetype
  /// components.
  void RemoveEntity(Entity e) noexcept {
    if (e.index >= records_.size())
      return;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return;

    Archetype &arch = archetypes_[rec.archetype_id];
    for (u32 c = 0; c < static_cast<u32>(arch.columns.size()); ++c) {
      arch.columns[c].SwapRemove(rec.row);
    }
    SwapRemoveEntityEntry(arch, rec.row);
    records_[e.index] = EntityRecord{};
  }

  /// Adds component T to `e`, which must not have one yet.
  template <typename T, typename... Args> T &Add(Entity e, u32 tick, Args &&...args) {
    const ComponentId id = ComponentIdFor<T>();
    EnsureTypeInfo<T>(id);

    MOSAIC_ASSERT(e.index < records_.size() && records_[e.index].row != U32_MAX,
                  "ArchetypeStorage::Add requires an attached live entity");

    const EntityRecord rec = records_[e.index];
    const u32 src_id = rec.archetype_id;
    const u32 src_row = rec.row;

    MOSAIC_CHECK(archetypes_[src_id].FindColumn(id) == U32_MAX,
                 "Component is already attached; use World::Set to replace it");

    const u32 dst_id = GetOrCreateAddTransition(src_id, id);
    Archetype &src = archetypes_[src_id];
    Archetype &dst = archetypes_[dst_id];

    const u32 dst_row = dst.Count();
    const u32 new_col = dst.FindColumn(id);
    MOSAIC_ASSERT(new_col != U32_MAX, "Target archetype missing added component column");

    // Construct the new component in the destination column.
    void *new_slot = dst.columns[new_col].PushUninitialized(tick, tick);
    ::new (new_slot) T(std::forward<Args>(args)...);
    dst.NotifyChanged(tick);

    // Move all surviving columns from src[src_row] -> dst[dst_row], preserving
    // ticks.
    u32 dst_c = 0u;
    for (u32 src_c = 0u; src_c < static_cast<u32>(src.columns.size()); ++src_c) {
      if (dst_c == new_col)
        ++dst_c;
      src.columns[src_c].MoveRowTo(src_row, dst.columns[dst_c]);
      dst.NotifyChanged(dst.columns[dst_c].MaxChangedTick());
      ++dst_c;
    }

    dst.entities.push_back(e);
    SwapRemoveEntityEntry(src, src_row);
    records_[e.index] = EntityRecord{.archetype_id = dst_id, .row = dst_row};

    return dst.columns[new_col].Data<T>()[dst_row];
  }

  /// Single-transition batch row allocation: moves an empty entity `e` directly
  /// into the archetype matching `sorted_unique_ids` and reserves one
  /// uninitialized slot in each column. Caller constructs each column via
  /// `columns[c].ElementPtr(row)`.
  struct BatchAllocation {
    u32 archetype_id = 0u;
    u32 row = U32_MAX;
  };

  [[nodiscard]] bool IsInEmptyArchetype(Entity e) const noexcept {
    return e.index < records_.size() && records_[e.index].row != U32_MAX &&
           records_[e.index].archetype_id == 0u;
  }

  [[nodiscard]] BatchAllocation AllocateBatchRow(Entity e, std::span<const ComponentId> sorted_ids,
                                                 u32 tick) {
    MOSAIC_ASSERT(e.index < records_.size() && records_[e.index].row != U32_MAX,
                  "ArchetypeStorage::AllocateBatchRow requires an attached entity");
    MOSAIC_ASSERT(records_[e.index].archetype_id == 0u,
                  "ArchetypeStorage::AllocateBatchRow expects a fresh entity "
                  "in the empty archetype");

    if (sorted_ids.empty()) {
      return BatchAllocation{.archetype_id = 0u, .row = records_[e.index].row};
    }

    const u32 dst_id = FindOrCreateArchetype(sorted_ids);
    Archetype &src = archetypes_[0];
    Archetype &dst = archetypes_[dst_id];
    const u32 src_row = records_[e.index].row;
    const u32 dst_row = dst.Count();

    for (u32 c = 0u; c < static_cast<u32>(dst.columns.size()); ++c) {
      (void)dst.columns[c].PushUninitialized(tick, tick);
    }
    dst.NotifyChanged(tick);
    dst.entities.push_back(e);
    SwapRemoveEntityEntry(src, src_row);
    records_[e.index] = EntityRecord{.archetype_id = dst_id, .row = dst_row};
    return BatchAllocation{.archetype_id = dst_id, .row = dst_row};
  }

  /// Takes over every entity of `source` with its components. `moved` holds the entity here for
  /// each entity index there, new to this storage. `source` must be cleared afterwards.
  void MoveAllFrom(ArchetypeStorage &source, std::span<const Entity> moved, u32 tick) {
    for (Archetype &src : source.archetypes_) {
      if (src.entities.empty())
        continue;
      for (const ArchetypeColumn &column : src.columns)
        RegisterTypeInfo(column.TypeInfo());
      const u32 dst_id = FindOrCreateArchetype(src.types);
      Archetype &dst = archetypes_[dst_id];
      for (size_t c = 0u; c < src.columns.size(); ++c)
        src.columns[c].MoveAllTo(dst.columns[c], tick);
      if (!src.columns.empty())
        dst.NotifyChanged(tick);
      for (const Entity old : src.entities) {
        const Entity e = moved[old.index];
        if (e.index >= records_.size())
          records_.resize(static_cast<size_t>(e.index) + 1u);
        records_[e.index] = EntityRecord{.archetype_id = dst_id, .row = dst.Count()};
        dst.entities.push_back(e);
      }
    }
  }

  /// Removes component `id` from `e` via O(1) graph transition edge.
  void RemoveById(Entity e, ComponentId id) noexcept {
    if (e.index >= records_.size())
      return;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return;

    const u32 src_id = rec.archetype_id;
    const u32 src_row = rec.row;
    const u32 remove_col = archetypes_[src_id].FindColumn(id);
    if (remove_col == U32_MAX)
      return;

    const u32 dst_id = GetOrCreateRemoveTransition(src_id, id);
    Archetype &src = archetypes_[src_id];
    Archetype &dst = archetypes_[dst_id];
    const u32 dst_row = dst.Count();

    u32 dst_c = 0u;
    for (u32 src_c = 0u; src_c < static_cast<u32>(src.columns.size()); ++src_c) {
      if (src_c == remove_col) {
        src.columns[src_c].SwapRemove(src_row);
      } else {
        src.columns[src_c].MoveRowTo(src_row, dst.columns[dst_c]);
        dst.NotifyChanged(dst.columns[dst_c].MaxChangedTick());
        ++dst_c;
      }
    }

    dst.entities.push_back(e);
    SwapRemoveEntityEntry(src, src_row);
    records_[e.index] = EntityRecord{.archetype_id = dst_id, .row = dst_row};
  }

  template <typename T> [[nodiscard]] MOSAIC_INLINE T *TryGetMutable(Entity e, u32 tick) noexcept {
    if (e.index >= records_.size())
      return nullptr;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return nullptr;
    Archetype &arch = archetypes_[rec.archetype_id];
    const u32 col = arch.FindColumn(ComponentIdFor<T>());
    if (col == U32_MAX)
      return nullptr;
    arch.columns[col].MarkChanged(rec.row, tick);
    arch.NotifyChanged(tick);
    return &arch.columns[col].Data<T>()[rec.row];
  }

  template <typename T> [[nodiscard]] MOSAIC_INLINE T *TryGetUnmarked(Entity e) noexcept {
    if (e.index >= records_.size())
      return nullptr;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return nullptr;
    Archetype &arch = archetypes_[rec.archetype_id];
    const u32 col = arch.FindColumn(ComponentIdFor<T>());
    if (col == U32_MAX)
      return nullptr;
    return &arch.columns[col].Data<T>()[rec.row];
  }

  template <typename T> [[nodiscard]] MOSAIC_INLINE const T *TryGetConst(Entity e) const noexcept {
    if (e.index >= records_.size())
      return nullptr;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return nullptr;
    const Archetype &arch = archetypes_[rec.archetype_id];
    const u32 col = arch.FindColumn(ComponentIdFor<T>());
    if (col == U32_MAX)
      return nullptr;
    return &arch.columns[col].Data<T>()[rec.row];
  }

  [[nodiscard]] MOSAIC_INLINE bool Has(Entity e, ComponentId id) const noexcept {
    if (e.index >= records_.size())
      return false;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return false;
    return archetypes_[rec.archetype_id].Has(id);
  }

  [[nodiscard]] u32 AddedTick(Entity e, ComponentId id) const noexcept {
    if (e.index >= records_.size())
      return 0u;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return 0u;
    const Archetype &arch = archetypes_[rec.archetype_id];
    const u32 col = arch.FindColumn(id);
    return col == U32_MAX ? 0u : arch.columns[col].AddedTick(rec.row);
  }

  [[nodiscard]] u32 ChangedTick(Entity e, ComponentId id) const noexcept {
    if (e.index >= records_.size())
      return 0u;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return 0u;
    const Archetype &arch = archetypes_[rec.archetype_id];
    const u32 col = arch.FindColumn(id);
    return col == U32_MAX ? 0u : arch.columns[col].ChangedTick(rec.row);
  }

  void MarkChanged(Entity e, ComponentId id, u32 tick) noexcept {
    if (e.index >= records_.size())
      return;
    const EntityRecord rec = records_[e.index];
    if (rec.row == U32_MAX)
      return;
    Archetype &arch = archetypes_[rec.archetype_id];
    const u32 col = arch.FindColumn(id);
    if (col != U32_MAX) {
      arch.columns[col].MarkChanged(rec.row, tick);
      arch.NotifyChanged(tick);
    }
  }

  [[nodiscard]] u64 ComponentCount(ComponentId id) const noexcept {
    if (id >= component_archetypes_.size())
      return 0u;
    u64 total = 0u;
    for (const ArchetypeColumnRef ref : component_archetypes_[id]) {
      const Archetype &arch = archetypes_[ref.archetype_id];
      if (!arch.retired)
        total += arch.Count();
    }
    return total;
  }

  /// Hot-reload safe teardown of one archetype component type: migrates all live
  /// entities out of archetypes containing `id` (destroying all instances of
  /// `id` while the owning DLL is still mapped), retires those archetypes,
  /// scrubs transition edges, and clears `type_infos_[id]`.
  void ResetComponent(ComponentId id) {
    if (id >= component_archetypes_.size())
      return;
    const auto refs = component_archetypes_[id];
    if (refs.empty()) {
      if (id < type_infos_.size())
        type_infos_[id] = ComponentTypeInfo{};
      return;
    }

    for (const ArchetypeColumnRef ref : refs) {
      const u32 arch_id = ref.archetype_id;
      if (archetypes_[arch_id].retired)
        continue;

      // Compute destination archetype without `id`.
      std::vector<ComponentId> without_id;
      without_id.reserve(archetypes_[arch_id].types.size());
      for (const ComponentId cid : archetypes_[arch_id].types)
        if (cid != id)
          without_id.push_back(cid);
      const u32 dst_id = FindOrCreateArchetype(without_id);

      // Migrate every entity out of `arch_id` -> `dst_id` (popping from back).
      while (!archetypes_[arch_id].entities.empty()) {
        const u32 src_row = archetypes_[arch_id].Count() - 1u;
        const Entity entity = archetypes_[arch_id].entities[src_row];
        Archetype &src = archetypes_[arch_id];
        Archetype &dst = archetypes_[dst_id];
        const u32 dst_row = dst.Count();

        u32 dst_c = 0u;
        for (u32 src_c = 0u; src_c < static_cast<u32>(src.columns.size()); ++src_c) {
          if (src.types[src_c] == id) {
            src.columns[src_c].SwapRemove(src_row);
          } else {
            src.columns[src_c].MoveRowTo(src_row, dst.columns[dst_c]);
            dst.NotifyChanged(dst.columns[dst_c].MaxChangedTick());
            ++dst_c;
          }
        }
        dst.entities.push_back(entity);
        src.entities.pop_back();
        records_[entity.index] = EntityRecord{.archetype_id = dst_id, .row = dst_row};
      }

      // Retire the now-empty archetype and remove it from lookup tables.
      Archetype &retired_arch = archetypes_[arch_id];
      if (const auto it = archetype_lookup_.find(ArchetypeKeyView(retired_arch.types));
          it != archetype_lookup_.end()) {
        archetype_lookup_.erase(it);
      }
      for (const ComponentId other_id : retired_arch.types) {
        if (other_id == id || other_id >= component_archetypes_.size())
          continue;
        std::erase_if(component_archetypes_[other_id],
                      [arch_id](const ArchetypeColumnRef &r) { return r.archetype_id == arch_id; });
      }
      retired_arch.columns.clear();
      retired_arch.types.clear();
      retired_arch.add_edges.Clear();
      retired_arch.remove_edges.Clear();
      retired_arch.max_changed_tick_.store(0u, std::memory_order_release);
      retired_arch.retired = true;
    }

    // Scrub all transition edges referencing `id` or any retired archetype.
    for (Archetype &arch : archetypes_) {
      if (arch.retired)
        continue;
      arch.add_edges.Erase(id);
      arch.remove_edges.Erase(id);
      arch.add_edges.EraseIf(
          [this](const ArchetypeEdgeTable::Edge &e) { return archetypes_[e.target].retired; });
      arch.remove_edges.EraseIf(
          [this](const ArchetypeEdgeTable::Edge &e) { return archetypes_[e.target].retired; });
    }

    component_archetypes_[id].clear();
    if (id < type_infos_.size())
      type_infos_[id] = ComponentTypeInfo{};
  }

  /// Points the type info of `info.id` and every column holding it at the
  /// functions in `info`, which must describe the same element type.
  void Rebind(const ComponentTypeInfo &info) noexcept {
    if (!HasTypeInfo(info.id))
      return;
    type_infos_[info.id] = info;
    if (info.id >= component_archetypes_.size())
      return;
    for (const ArchetypeColumnRef ref : component_archetypes_[info.id])
      archetypes_[ref.archetype_id].columns[ref.column_index].Rebind(info);
  }

  /// Ids with cached type info, each paired with one of its lifecycle functions.
  template <typename Fn> void ForEachTypeInfo(Fn &&fn) const {
    for (const ComponentTypeInfo &info : type_infos_)
      if (info.IsValid())
        fn(info.id, reinterpret_cast<const void *>(info.destroy));
  }

  /// Also drops type info: its function pointers may live in a module that is
  /// unloaded before the storage is used again.
  void Clear() noexcept {
    archetypes_.clear();
    archetype_lookup_.clear();
    records_.clear();
    type_infos_.clear();
    for (auto &refs : component_archetypes_)
      refs.clear();
    InitEmptyArchetype();
  }

  [[nodiscard]] Result<ArchetypeStorage> Clone() const {
    ArchetypeStorage copy;
    copy.archetypes_.clear();
    copy.archetypes_.reserve(archetypes_.size());
    for (const Archetype &src : archetypes_) {
      Archetype dst;
      dst.id = src.id;
      dst.types = src.types;
      dst.entities = src.entities;
      dst.add_edges = src.add_edges;
      dst.remove_edges = src.remove_edges;
      dst.max_changed_tick_.store(src.max_changed_tick_.load(std::memory_order_acquire),
                                  std::memory_order_release);
      dst.retired = src.retired;
      dst.columns.reserve(src.columns.size());
      for (const ArchetypeColumn &col : src.columns) {
        Result<ArchetypeColumn> cloned_col = col.Clone();
        if (!cloned_col)
          return std::unexpected(std::move(cloned_col.error()));
        dst.columns.push_back(std::move(*cloned_col));
      }
      copy.archetypes_.push_back(std::move(dst));
    }
    copy.archetype_lookup_ = archetype_lookup_;
    copy.records_ = records_;
    copy.type_infos_ = type_infos_;
    copy.component_archetypes_ = component_archetypes_;
    return copy;
  }

  void ClampChangeTicks(u32 now) noexcept {
    for (Archetype &archetype : archetypes_)
      archetype.ClampChangeTicks(now);
  }

  [[nodiscard]] MOSAIC_INLINE u32 ActiveArchetypeCount() const noexcept {
    u32 count = 0u;
    for (const Archetype &a : archetypes_)
      if (!a.retired)
        ++count;
    return count;
  }

  [[nodiscard]] MOSAIC_INLINE Archetype &ArchetypeAt(u32 id) noexcept { return archetypes_[id]; }
  [[nodiscard]] MOSAIC_INLINE const Archetype &ArchetypeAt(u32 id) const noexcept {
    return archetypes_[id];
  }

  [[nodiscard]] MOSAIC_INLINE std::span<const ArchetypeColumnRef>
  ArchetypesWithComponent(ComponentId id) const noexcept {
    if (id >= component_archetypes_.size())
      return {};
    return component_archetypes_[id];
  }

  [[nodiscard]] MOSAIC_INLINE EntityRecord RecordOf(u32 entity_index) const noexcept {
    return entity_index < records_.size() ? records_[entity_index] : EntityRecord{};
  }

private:
  void CheckLayout(ComponentId id, size_t size, size_t align) const noexcept {
    MOSAIC_CHECK(type_infos_[id].size == size && type_infos_[id].align == align,
                 "Two component types share an id: rename one of them");
  }

  void InitEmptyArchetype() {
    Archetype empty;
    empty.id = 0u;
    archetypes_.push_back(std::move(empty));
    archetype_lookup_.emplace(ArchetypeKey{}, 0u);
  }

  void EnsureComponentSlot(ComponentId id) {
    const size_t needed = static_cast<size_t>(id) + 1u;
    if (type_infos_.size() < needed)
      type_infos_.resize(needed);
    if (component_archetypes_.size() < needed)
      component_archetypes_.resize(needed);
  }

  void SwapRemoveEntityEntry(Archetype &arch, u32 row) noexcept {
    const u32 last = arch.Count() - 1u;
    if (row != last) {
      const Entity moved = arch.entities[last];
      arch.entities[row] = moved;
      records_[moved.index].row = row;
    }
    arch.entities.pop_back();
  }

  [[nodiscard]] u32 FindOrCreateArchetype(std::span<const ComponentId> sorted_ids) {
    const ArchetypeKeyView view(sorted_ids);
    if (const auto it = archetype_lookup_.find(view); it != archetype_lookup_.end())
      return it->second;

    ArchetypeKey key(std::vector<ComponentId>(sorted_ids.begin(), sorted_ids.end()));
    const u32 new_id = static_cast<u32>(archetypes_.size());
    Archetype arch;
    arch.id = new_id;
    arch.types = key.types;
    arch.columns.reserve(arch.types.size());
    for (u32 c = 0u; c < static_cast<u32>(arch.types.size()); ++c) {
      const ComponentId cid = arch.types[c];
      MOSAIC_CHECK(cid < type_infos_.size() && type_infos_[cid].IsValid(),
                   "ArchetypeStorage: component type info missing while "
                   "creating archetype");
      arch.columns.emplace_back(type_infos_[cid]);
      component_archetypes_[cid].push_back(
          ArchetypeColumnRef{.archetype_id = new_id, .column_index = c});
    }
    archetypes_.push_back(std::move(arch));
    archetype_lookup_.emplace(std::move(key), new_id);
    return new_id;
  }

  [[nodiscard]] u32 GetOrCreateAddTransition(u32 src_id, ComponentId add_id) {
    if (const u32 cached = archetypes_[src_id].add_edges.Find(add_id); cached != U32_MAX)
      return cached;

    const auto &src_types = archetypes_[src_id].types;
    const size_t next_size = src_types.size() + 1u;
    constexpr size_t kInlineIds = 16u;
    std::array<ComponentId, kInlineIds> inline_ids{};
    std::vector<ComponentId> heap_ids;
    ComponentId *out = inline_ids.data();
    if (next_size > kInlineIds) {
      heap_ids.resize(next_size);
      out = heap_ids.data();
    }

    size_t dst_i = 0u;
    bool inserted = false;
    for (const ComponentId cid : src_types) {
      if (!inserted && add_id < cid) {
        out[dst_i++] = add_id;
        inserted = true;
      }
      out[dst_i++] = cid;
    }
    if (!inserted)
      out[dst_i++] = add_id;

    const u32 dst_id = FindOrCreateArchetype(std::span<const ComponentId>(out, next_size));
    archetypes_[src_id].add_edges.Set(add_id, dst_id);
    archetypes_[dst_id].remove_edges.Set(add_id, src_id);
    return dst_id;
  }

  [[nodiscard]] u32 GetOrCreateRemoveTransition(u32 src_id, ComponentId rem_id) {
    if (const u32 cached = archetypes_[src_id].remove_edges.Find(rem_id); cached != U32_MAX)
      return cached;

    const auto &src_types = archetypes_[src_id].types;
    const size_t next_size = src_types.size() - 1u;
    constexpr size_t kInlineIds = 16u;
    std::array<ComponentId, kInlineIds> inline_ids{};
    std::vector<ComponentId> heap_ids;
    ComponentId *out = inline_ids.data();
    if (next_size > kInlineIds) {
      heap_ids.resize(next_size);
      out = heap_ids.data();
    }

    size_t dst_i = 0u;
    for (const ComponentId cid : src_types) {
      if (cid != rem_id)
        out[dst_i++] = cid;
    }

    const u32 dst_id = FindOrCreateArchetype(std::span<const ComponentId>(out, next_size));
    archetypes_[src_id].remove_edges.Set(rem_id, dst_id);
    archetypes_[dst_id].add_edges.Set(rem_id, src_id);
    return dst_id;
  }

  std::vector<Archetype> archetypes_;
  std::unordered_map<ArchetypeKey, u32, ArchetypeKeyHash, ArchetypeKeyEqual> archetype_lookup_;
  std::vector<EntityRecord> records_;
  std::vector<ComponentTypeInfo> type_infos_;
  std::vector<std::vector<ArchetypeColumnRef>> component_archetypes_;
};

} // namespace mosaic::ecs::detail
