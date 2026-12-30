#pragma once

#include <atomic>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/ecs/component_traits.hpp>
#include <mosaic/ecs/entity.hpp>

namespace mosaic::ecs {

/// Sparse-set component storage: O(1) add/remove, contiguous iteration,
/// and per-entity plus summary change-detection ticks.
struct BaseSparseSet {
  const u32 element_size;
  const u32 element_align;

  BaseSparseSet(u32 size, u32 align) noexcept : element_size(size), element_align(align) {}
  virtual ~BaseSparseSet() = default;
  virtual void Remove(u32 index) noexcept = 0;
  virtual bool Has(u32 index) const noexcept = 0;
  virtual u64 size() const noexcept = 0;
  virtual u32 MaxAddedTick() const noexcept = 0;
  virtual u32 MaxChangedTick() const noexcept = 0;
  virtual u32 AddedTickForEntity(u32 index) const noexcept = 0;
  virtual u32 ChangedTickForEntity(u32 index) const noexcept = 0;
  virtual void MarkChangedForEntity(u32 index, u32 tick) noexcept = 0;
  virtual void ClampChangeTicks(u32 now) noexcept = 0;
  virtual std::vector<Entity> &GetEntities() noexcept = 0;
  virtual const std::vector<Entity> &GetEntities() const noexcept = 0;
  [[nodiscard]] virtual Result<std::unique_ptr<BaseSparseSet>> Clone() const = 0;
  /// Moves every component into `dst`, a set of the same type or null for a new one, as added at
  /// `tick`. `moved` holds the owner there for each entity index here.
  virtual void MoveAllTo(std::unique_ptr<BaseSparseSet> &dst, std::span<const Entity> moved,
                         u32 tick) = 0;
  /// An address inside the code image that instantiated this set.
  [[nodiscard]] virtual const void *CodeAddress() const noexcept = 0;
};

template <typename T> struct SparseSet final : BaseSparseSet {
  static constexpr u32 ABSENT = U32_MAX;

  std::vector<u32> sparse;        // entity.index -> dense slot
  std::vector<T> dense;           // packed components
  std::vector<Entity> entities;   // parallel to dense
  std::vector<u32> added_ticks;   // parallel to dense
  std::vector<u32> changed_ticks; // parallel to dense
  u32 max_added_tick = 0;
  std::atomic<u32> max_changed_tick{0u};

  static void UpdateMaxTick(std::atomic<u32> &target, u32 tick) noexcept {
    if (tick == 0u)
      return;
    u32 cur = target.load(std::memory_order_acquire);
    while (cur == 0u || IsTickNewer(tick, cur)) {
      if (target.compare_exchange_weak(cur, tick, std::memory_order_release,
                                       std::memory_order_acquire)) {
        return;
      }
    }
  }

  SparseSet() : BaseSparseSet(sizeof(T), alignof(T)) {
    sparse.reserve(256);
    dense.reserve(256);
    entities.reserve(256);
    added_ticks.reserve(256);
    changed_ticks.reserve(256);
  }

  SparseSet(const SparseSet &other)
    requires std::is_copy_constructible_v<T>
      : BaseSparseSet(other), sparse(other.sparse), dense(other.dense), entities(other.entities),
        added_ticks(other.added_ticks), changed_ticks(other.changed_ticks),
        max_added_tick(other.max_added_tick),
        max_changed_tick(other.max_changed_tick.load(std::memory_order_acquire)) {}

  SparseSet &operator=(const SparseSet &other)
    requires std::is_copy_constructible_v<T>
  {
    if (this == &other)
      return *this;
    sparse = other.sparse;
    dense = other.dense;
    entities = other.entities;
    added_ticks = other.added_ticks;
    changed_ticks = other.changed_ticks;
    max_added_tick = other.max_added_tick;
    max_changed_tick.store(other.max_changed_tick.load(std::memory_order_acquire),
                           std::memory_order_release);
    return *this;
  }

  SparseSet(SparseSet &&other) noexcept
      : BaseSparseSet(other), sparse(std::move(other.sparse)), dense(std::move(other.dense)),
        entities(std::move(other.entities)), added_ticks(std::move(other.added_ticks)),
        changed_ticks(std::move(other.changed_ticks)), max_added_tick(other.max_added_tick),
        max_changed_tick(other.max_changed_tick.load(std::memory_order_acquire)) {
    other.max_added_tick = 0;
    other.max_changed_tick.store(0u, std::memory_order_release);
  }

  SparseSet &operator=(SparseSet &&other) noexcept {
    if (this == &other)
      return *this;
    sparse = std::move(other.sparse);
    dense = std::move(other.dense);
    entities = std::move(other.entities);
    added_ticks = std::move(other.added_ticks);
    changed_ticks = std::move(other.changed_ticks);
    max_added_tick = other.max_added_tick;
    max_changed_tick.store(other.max_changed_tick.load(std::memory_order_acquire),
                           std::memory_order_release);
    other.max_added_tick = 0;
    other.max_changed_tick.store(0u, std::memory_order_release);
    return *this;
  }

  template <typename... Args>
  T &AddWithTick(Entity e, u32 tick,
                 Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
    if (e.index >= sparse.size())
      sparse.resize(e.index + 1, ABSENT);
    MOSAIC_CHECK(sparse[e.index] == ABSENT,
                 "Component is already attached; use World::Set to replace it");

    const u32 slot = static_cast<u32>(dense.size());
    dense.emplace_back(std::forward<Args>(args)...);
    entities.push_back(e);
    added_ticks.push_back(tick);
    changed_ticks.push_back(tick);
    sparse[e.index] = slot;
    max_added_tick = tick;
    UpdateMaxTick(max_changed_tick, tick);
    return dense.back();
  }

  template <typename... Args>
  T &Add(Entity e, Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
    return AddWithTick(e, 1u, std::forward<Args>(args)...);
  }

  void Remove(u32 index) noexcept override {
    if (index >= sparse.size() || sparse[index] == ABSENT) [[unlikely]]
      return;

    const u32 slot = sparse[index];
    const u32 last = static_cast<u32>(dense.size() - 1);

    if (slot != last) {
      dense[slot] = std::move(dense[last]);
      entities[slot] = entities[last];
      added_ticks[slot] = added_ticks[last];
      changed_ticks[slot] = changed_ticks[last];
      sparse[entities[slot].index] = slot;
    }
    dense.pop_back();
    entities.pop_back();
    added_ticks.pop_back();
    changed_ticks.pop_back();
    sparse[index] = ABSENT;
  }

  [[nodiscard]] MOSAIC_INLINE T *Get(u32 index) noexcept {
    if (index >= sparse.size() || sparse[index] == ABSENT) [[unlikely]]
      return nullptr;
    return &dense[sparse[index]];
  }

  [[nodiscard]] MOSAIC_INLINE T *GetMutableWithTick(u32 index, u32 tick) noexcept {
    if (index >= sparse.size() || sparse[index] == ABSENT) [[unlikely]]
      return nullptr;
    const u32 slot = sparse[index];
    changed_ticks[slot] = tick;
    UpdateMaxTick(max_changed_tick, tick);
    return &dense[slot];
  }

  [[nodiscard]] MOSAIC_INLINE const T *Get(u32 index) const noexcept {
    if (index >= sparse.size() || sparse[index] == ABSENT) [[unlikely]]
      return nullptr;
    return &dense[sparse[index]];
  }

  [[nodiscard]] MOSAIC_INLINE bool Has(u32 index) const noexcept override {
    return index < sparse.size() && sparse[index] != ABSENT;
  }

  MOSAIC_INLINE u64 size() const noexcept override { return dense.size(); }
  MOSAIC_INLINE u32 MaxAddedTick() const noexcept override { return max_added_tick; }
  MOSAIC_INLINE u32 MaxChangedTick() const noexcept override {
    return max_changed_tick.load(std::memory_order_acquire);
  }

  MOSAIC_INLINE u32 AddedTickForEntity(u32 index) const noexcept override {
    if (index >= sparse.size() || sparse[index] == ABSENT)
      return 0u;
    return added_ticks[sparse[index]];
  }

  MOSAIC_INLINE u32 ChangedTickForEntity(u32 index) const noexcept override {
    if (index >= sparse.size() || sparse[index] == ABSENT)
      return 0u;
    return changed_ticks[sparse[index]];
  }

  MOSAIC_INLINE void MarkChangedForEntity(u32 index, u32 tick) noexcept override {
    if (index >= sparse.size() || sparse[index] == ABSENT)
      return;
    changed_ticks[sparse[index]] = tick;
    UpdateMaxTick(max_changed_tick, tick);
  }

  void ClampChangeTicks(u32 now) noexcept override {
    for (auto *ticks : {&added_ticks, &changed_ticks})
      for (u32 &tick : *ticks)
        tick = ClampChangeTick(tick, now);
    max_added_tick = ClampChangeTick(max_added_tick, now);
    max_changed_tick.store(ClampChangeTick(max_changed_tick.load(), now));
  }

  MOSAIC_INLINE void TouchDense(u64 dense_index, u32 tick) noexcept {
    changed_ticks[dense_index] = tick;
    UpdateMaxTick(max_changed_tick, tick);
  }

  [[nodiscard]] MOSAIC_INLINE u32 *ChangedTickPtrAtDense(u64 dense_index) noexcept {
    return &changed_ticks[dense_index];
  }

  [[nodiscard]] MOSAIC_INLINE std::atomic<u32> *MaxChangedTickPtr() noexcept {
    return &max_changed_tick;
  }

  MOSAIC_INLINE std::vector<Entity> &GetEntities() noexcept override { return entities; }
  MOSAIC_INLINE const std::vector<Entity> &GetEntities() const noexcept override {
    return entities;
  }

  static void CodeMarker() noexcept {}
  [[nodiscard]] const void *CodeAddress() const noexcept override {
    return reinterpret_cast<const void *>(&SparseSet::CodeMarker);
  }

  [[nodiscard]] Result<std::unique_ptr<BaseSparseSet>> Clone() const override {
    if constexpr (std::is_copy_constructible_v<T>) {
      return std::unique_ptr<BaseSparseSet>(std::make_unique<SparseSet<T>>(*this));
    } else {
      if (!dense.empty()) {
        return std::unexpected(Error(ErrorCategory::InvalidArgument,
                                     "SparseSet::Clone: component type is not "
                                     "copy-constructible"));
      }
      return std::unique_ptr<BaseSparseSet>(std::make_unique<SparseSet<T>>());
    }
  }

  void MoveAllTo(std::unique_ptr<BaseSparseSet> &dst, std::span<const Entity> moved,
                 u32 tick) override {
    if (!dst)
      dst = std::make_unique<SparseSet<T>>();
    MOSAIC_CHECK(dst->element_size == sizeof(T) && dst->element_align == alignof(T),
                 "Two component types share an id: rename one of them");
    auto &target = static_cast<SparseSet<T> &>(*dst);
    for (size_t slot = 0u; slot < dense.size(); ++slot)
      target.AddWithTick(moved[entities[slot].index], tick, std::move(dense[slot]));
    *this = SparseSet<T>{};
  }

  [[nodiscard]] MOSAIC_INLINE u64 GetDenseIndex(Entity e) const noexcept {
    if (e.index >= sparse.size() || sparse[e.index] == ABSENT) [[unlikely]]
      return U64_MAX;
    return sparse[e.index];
  }
};

} // namespace mosaic::ecs
