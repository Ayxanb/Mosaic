#pragma once

// Archetype SoA table building blocks: per-world ComponentTypeInfo, aligned
// ArchetypeColumn with per-row change ticks, ArchetypeKey/ArchetypeKeyView with
// transparent lookup, compact inline-first ArchetypeEdgeTable, and Archetype
// table with per-archetype max_changed_tick_ tracking.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/component_traits.hpp>
#include <mosaic/ecs/entity.hpp>

namespace mosaic::ecs::detail {

/// Returns the newer of two monotonic change ticks (0 means unset).
[[nodiscard]] constexpr u32 MaxChangeTick(u32 a, u32 b) noexcept {
  return IsTickNewer(b, a) ? b : a;
}

/// Atomically advances `target` to `tick` if `tick` is strictly newer.
inline void UpdateMaxChangedTick(std::atomic<u32> &target, u32 tick) noexcept {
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

/// Per-world type-erased component lifecycle descriptors. Stored strictly inside
/// each ecs::World (never process-global) and cleared by World::ResetComponent() so
/// unloading a gameplay DLL never leaves dangling code pointers.
struct ComponentTypeInfo {
  ComponentId id = kInvalidComponentId;
  u32 size = 0;
  u32 align = 1;
  bool trivially_relocatable = false;
  bool is_copyable = false;

  void (*move_construct)(void *dst, void *src) noexcept = nullptr;
  void (*destroy)(void *ptr) noexcept = nullptr;
  void (*copy_construct)(void *dst, const void *src) = nullptr;

  [[nodiscard]] constexpr bool IsValid() const noexcept {
    return id != kInvalidComponentId && size > 0;
  }
};

template <typename T>
[[nodiscard]] ComponentTypeInfo MakeComponentTypeInfo(ComponentId id) noexcept {
  static_assert(std::is_move_constructible_v<T>,
                "Archetype-stored ECS components must be move-constructible (use "
                "StorageMode::Sparse for non-relocatable types)");
  ComponentTypeInfo info{};
  info.id = id;
  info.size = static_cast<u32>(sizeof(T));
  info.align = static_cast<u32>(alignof(T));
  info.trivially_relocatable = std::is_trivially_copyable_v<T>;
  info.is_copyable = std::is_copy_constructible_v<T>;
  info.move_construct = [](void *dst, void *src) noexcept {
    ::new (dst) T(std::move(*static_cast<T *>(src)));
  };
  info.destroy = [](void *ptr) noexcept { std::destroy_at(static_cast<T *>(ptr)); };
  if constexpr (std::is_copy_constructible_v<T>) {
    info.copy_construct = [](void *dst, const void *src) {
      ::new (dst) T(*static_cast<const T *>(src));
    };
  }
  return info;
}

/// Contiguous aligned SoA column for one component type inside an Archetype.
class ArchetypeColumn {
public:
  ArchetypeColumn() = default;
  explicit ArchetypeColumn(const ComponentTypeInfo &info) : info_(info) {}

  ~ArchetypeColumn() { Release(); }

  ArchetypeColumn(const ArchetypeColumn &) = delete;
  ArchetypeColumn &operator=(const ArchetypeColumn &) = delete;

  ArchetypeColumn(ArchetypeColumn &&other) noexcept
      : info_(other.info_), data_(other.data_), size_(other.size_), capacity_(other.capacity_),
        added_ticks_(std::move(other.added_ticks_)),
        changed_ticks_(std::move(other.changed_ticks_)), max_added_tick_(other.max_added_tick_),
        max_changed_tick_(other.max_changed_tick_.load(std::memory_order_acquire)) {
    other.data_ = nullptr;
    other.size_ = 0;
    other.capacity_ = 0;
    other.max_added_tick_ = 0;
    other.max_changed_tick_.store(0u, std::memory_order_release);
  }

  ArchetypeColumn &operator=(ArchetypeColumn &&other) noexcept {
    if (this == &other)
      return *this;
    Release();
    info_ = other.info_;
    data_ = other.data_;
    size_ = other.size_;
    capacity_ = other.capacity_;
    added_ticks_ = std::move(other.added_ticks_);
    changed_ticks_ = std::move(other.changed_ticks_);
    max_added_tick_ = other.max_added_tick_;
    max_changed_tick_.store(other.max_changed_tick_.load(std::memory_order_acquire),
                            std::memory_order_release);
    other.data_ = nullptr;
    other.size_ = 0;
    other.capacity_ = 0;
    other.max_added_tick_ = 0;
    other.max_changed_tick_.store(0u, std::memory_order_release);
    return *this;
  }

  /// Replaces the lifecycle functions; the element layout must be unchanged.
  void Rebind(const ComponentTypeInfo &info) noexcept { info_ = info; }

  void Reserve(u32 new_capacity) {
    if (new_capacity <= capacity_)
      return;
    MOSAIC_CHECK(static_cast<u64>(new_capacity) * static_cast<u64>(info_.size) <=
                     static_cast<u64>(SIZE_MAX),
                 "ArchetypeColumn::Reserve: allocation byte size overflow");
    const size_t alloc_align = AllocAlign();
    const size_t total_bytes = static_cast<size_t>(new_capacity) * info_.size;
    std::byte *next =
        static_cast<std::byte *>(::operator new(total_bytes, std::align_val_t{alloc_align}));

    if (size_ > 0) {
      if (info_.trivially_relocatable) {
        std::memcpy(next, data_, static_cast<size_t>(size_) * info_.size);
      } else {
        for (u32 i = 0; i < size_; ++i) {
          void *src = data_ + static_cast<size_t>(i) * info_.size;
          void *dst = next + static_cast<size_t>(i) * info_.size;
          info_.move_construct(dst, src);
          info_.destroy(src);
        }
      }
    }

    if (data_)
      ::operator delete(data_, std::align_val_t{alloc_align});
    data_ = next;
    capacity_ = new_capacity;
    added_ticks_.reserve(new_capacity);
    changed_ticks_.reserve(new_capacity);
  }

  /// Appends one uninitialized element slot and records its initial ticks.
  /// Caller MUST construct an object in the returned pointer immediately.
  [[nodiscard]] void *PushUninitialized(u32 added_tick, u32 changed_tick) {
    if (size_ == capacity_) {
      MOSAIC_CHECK(capacity_ <= (std::numeric_limits<u32>::max() / 2u),
                   "ArchetypeColumn::PushUninitialized: u32 capacity overflow");
      const u32 next_cap = capacity_ == 0u ? 16u : capacity_ * 2u;
      MOSAIC_CHECK(static_cast<u64>(next_cap) * static_cast<u64>(info_.size) <=
                       static_cast<u64>(SIZE_MAX),
                   "ArchetypeColumn::PushUninitialized: allocation byte size overflow");
      Reserve(next_cap);
    }
    void *slot = data_ + static_cast<size_t>(size_) * info_.size;
    ++size_;
    added_ticks_.push_back(added_tick);
    changed_ticks_.push_back(changed_tick);
    max_added_tick_ = MaxChangeTick(max_added_tick_, added_tick);
    UpdateMaxChangedTick(max_changed_tick_, changed_tick);
    return slot;
  }

  /// Moves element at `src_row` out of this column into the back of `dst`
  /// (preserving its added/changed ticks), then swap-removes `src_row` here.
  void MoveRowTo(u32 src_row, ArchetypeColumn &dst) {
    const u32 added = added_ticks_[src_row];
    const u32 changed = changed_ticks_[src_row];
    void *dst_ptr = dst.PushUninitialized(added, changed);
    void *src_ptr = ElementPtr(src_row);
    if (info_.trivially_relocatable) {
      std::memcpy(dst_ptr, src_ptr, info_.size);
    } else {
      info_.move_construct(dst_ptr, src_ptr);
    }
    SwapRemove(src_row);
  }

  /// Appends every element to `dst`, a column of the same type, as added at `tick`, and leaves this
  /// one empty.
  void MoveAllTo(ArchetypeColumn &dst, u32 tick) {
    if (size_ == 0u)
      return;
    const u64 needed = static_cast<u64>(dst.size_) + size_;
    MOSAIC_CHECK(needed <= std::numeric_limits<u32>::max() / 2u,
                 "ArchetypeColumn::MoveAllTo: u32 capacity overflow");
    if (needed > dst.capacity_)
      dst.Reserve(std::max(static_cast<u32>(needed), dst.capacity_ * 2u));
    if (info_.trivially_relocatable) {
      std::memcpy(dst.ElementPtr(dst.size_), data_, static_cast<size_t>(size_) * info_.size);
    } else {
      for (u32 row = 0u; row < size_; ++row)
        info_.move_construct(dst.ElementPtr(dst.size_ + row), ElementPtr(row));
    }
    dst.size_ = static_cast<u32>(needed);
    dst.added_ticks_.resize(needed, tick);
    dst.changed_ticks_.resize(needed, tick);
    dst.max_added_tick_ = MaxChangeTick(dst.max_added_tick_, tick);
    UpdateMaxChangedTick(dst.max_changed_tick_, tick);
    Clear();
  }

  /// Destroys element at `row` and moves the last element into its slot.
  void SwapRemove(u32 row) noexcept {
    MOSAIC_ASSERT(row < size_, "ArchetypeColumn::SwapRemove out of bounds");
    const u32 last = size_ - 1u;
    void *dst = ElementPtr(row);
    if (!info_.trivially_relocatable)
      info_.destroy(dst);

    if (row != last) {
      void *src = ElementPtr(last);
      if (info_.trivially_relocatable) {
        std::memcpy(dst, src, info_.size);
      } else {
        info_.move_construct(dst, src);
        info_.destroy(src);
      }
      added_ticks_[row] = added_ticks_[last];
      changed_ticks_[row] = changed_ticks_[last];
    }

    --size_;
    added_ticks_.pop_back();
    changed_ticks_.pop_back();
  }

  void Clear() noexcept {
    if (!info_.trivially_relocatable && data_) {
      for (u32 i = 0; i < size_; ++i)
        info_.destroy(ElementPtr(i));
    }
    size_ = 0u;
    added_ticks_.clear();
    changed_ticks_.clear();
    max_added_tick_ = 0u;
    max_changed_tick_.store(0u, std::memory_order_release);
  }

  [[nodiscard]] Result<ArchetypeColumn> Clone() const {
    ArchetypeColumn copy(info_);
    if (size_ == 0u)
      return copy;

    if (!info_.is_copyable || info_.copy_construct == nullptr) {
      return std::unexpected(Error(ErrorCategory::InvalidArgument,
                                   "ArchetypeColumn::Clone: component type is not "
                                   "copy-constructible"));
    }

    copy.Reserve(size_);
    if (info_.trivially_relocatable) {
      std::memcpy(copy.data_, data_, static_cast<size_t>(size_) * info_.size);
    } else {
      for (u32 i = 0; i < size_; ++i) {
        info_.copy_construct(copy.data_ + static_cast<size_t>(i) * info_.size, ElementPtr(i));
      }
    }
    copy.size_ = size_;
    copy.added_ticks_ = added_ticks_;
    copy.changed_ticks_ = changed_ticks_;
    copy.max_added_tick_ = max_added_tick_;
    copy.max_changed_tick_.store(max_changed_tick_.load(std::memory_order_acquire),
                                 std::memory_order_release);
    return copy;
  }

  [[nodiscard]] MOSAIC_INLINE void *ElementPtr(u32 row) noexcept {
    return data_ + static_cast<size_t>(row) * info_.size;
  }

  [[nodiscard]] MOSAIC_INLINE const void *ElementPtr(u32 row) const noexcept {
    return data_ + static_cast<size_t>(row) * info_.size;
  }

  template <typename T> [[nodiscard]] MOSAIC_INLINE T *Data() noexcept {
    return reinterpret_cast<T *>(data_);
  }

  template <typename T> [[nodiscard]] MOSAIC_INLINE const T *Data() const noexcept {
    return reinterpret_cast<const T *>(data_);
  }

  [[nodiscard]] MOSAIC_INLINE u32 Size() const noexcept { return size_; }
  [[nodiscard]] MOSAIC_INLINE bool Empty() const noexcept { return size_ == 0u; }
  [[nodiscard]] MOSAIC_INLINE u32 MaxAddedTick() const noexcept { return max_added_tick_; }
  [[nodiscard]] MOSAIC_INLINE u32 MaxChangedTick() const noexcept {
    return max_changed_tick_.load(std::memory_order_acquire);
  }
  [[nodiscard]] MOSAIC_INLINE std::atomic<u32> *MaxChangedTickPtr() noexcept {
    return &max_changed_tick_;
  }

  [[nodiscard]] MOSAIC_INLINE u32 AddedTick(u32 row) const noexcept { return added_ticks_[row]; }
  [[nodiscard]] MOSAIC_INLINE u32 ChangedTick(u32 row) const noexcept {
    return changed_ticks_[row];
  }
  [[nodiscard]] MOSAIC_INLINE u32 *ChangedTicksData() noexcept { return changed_ticks_.data(); }
  [[nodiscard]] MOSAIC_INLINE const u32 *ChangedTicksData() const noexcept {
    return changed_ticks_.data();
  }

  MOSAIC_INLINE void MarkChanged(u32 row, u32 tick) noexcept {
    changed_ticks_[row] = tick;
    UpdateMaxChangedTick(max_changed_tick_, tick);
  }

  MOSAIC_INLINE void MarkSummaryChanged(u32 tick) noexcept {
    UpdateMaxChangedTick(max_changed_tick_, tick);
  }

  MOSAIC_INLINE void MarkAllChanged(u32 tick) noexcept {
    std::fill(changed_ticks_.begin(), changed_ticks_.end(), tick);
    UpdateMaxChangedTick(max_changed_tick_, tick);
  }

  [[nodiscard]] const ComponentTypeInfo &TypeInfo() const noexcept { return info_; }

  void ClampChangeTicks(u32 now) noexcept {
    for (auto *ticks : {&added_ticks_, &changed_ticks_})
      for (u32 &tick : *ticks)
        tick = ClampChangeTick(tick, now);
    max_added_tick_ = ClampChangeTick(max_added_tick_, now);
    max_changed_tick_.store(ClampChangeTick(max_changed_tick_.load(), now));
  }

private:
  [[nodiscard]] size_t AllocAlign() const noexcept {
    return std::max<size_t>(alignof(std::max_align_t), info_.align);
  }

  void Release() noexcept {
    Clear();
    if (data_) {
      ::operator delete(data_, std::align_val_t{AllocAlign()});
      data_ = nullptr;
      capacity_ = 0u;
    }
  }

  ComponentTypeInfo info_{};
  std::byte *data_ = nullptr;
  u32 size_ = 0u;
  u32 capacity_ = 0u;
  std::vector<u32> added_ticks_;
  std::vector<u32> changed_ticks_;
  u32 max_added_tick_ = 0u;
  std::atomic<u32> max_changed_tick_{0u};
};

/// Hashable canonical archetype signature (sorted unique ComponentIds).
struct ArchetypeKey {
  std::vector<ComponentId> types;
  u64 hash = 0u;

  ArchetypeKey() = default;
  explicit ArchetypeKey(std::vector<ComponentId> sorted_types)
      : types(std::move(sorted_types)), hash(ComputeHash(types)) {}

  [[nodiscard]] static u64 ComputeHash(std::span<const ComponentId> sorted) noexcept {
    u64 h = base::kFnv1a64Offset;
    for (const ComponentId id : sorted)
      h = base::HashCombine64(h, id);
    return h;
  }

  [[nodiscard]] bool operator==(const ArchetypeKey &other) const noexcept {
    return hash == other.hash && types == other.types;
  }
};

/// Non-owning view of a canonical sorted ComponentId signature for zero-alloc
/// transparent unordered_map probing.
struct ArchetypeKeyView {
  std::span<const ComponentId> types;
  u64 hash = 0u;

  ArchetypeKeyView() noexcept = default;
  explicit ArchetypeKeyView(std::span<const ComponentId> sorted_types) noexcept
      : types(sorted_types), hash(ArchetypeKey::ComputeHash(sorted_types)) {}
};

struct ArchetypeKeyHash {
  using is_transparent = void;

  [[nodiscard]] size_t operator()(const ArchetypeKey &key) const noexcept {
    return static_cast<size_t>(key.hash);
  }
  [[nodiscard]] size_t operator()(const ArchetypeKeyView &view) const noexcept {
    return static_cast<size_t>(view.hash);
  }
};

struct ArchetypeKeyEqual {
  using is_transparent = void;

  [[nodiscard]] static bool SpanEqual(std::span<const ComponentId> a,
                                      std::span<const ComponentId> b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
  }

  [[nodiscard]] bool operator()(const ArchetypeKey &a, const ArchetypeKey &b) const noexcept {
    return a.hash == b.hash && SpanEqual(a.types, b.types);
  }
  [[nodiscard]] bool operator()(const ArchetypeKey &a, const ArchetypeKeyView &b) const noexcept {
    return a.hash == b.hash && SpanEqual(a.types, b.types);
  }
  [[nodiscard]] bool operator()(const ArchetypeKeyView &a, const ArchetypeKey &b) const noexcept {
    return a.hash == b.hash && SpanEqual(a.types, b.types);
  }
  [[nodiscard]] bool operator()(const ArchetypeKeyView &a,
                                const ArchetypeKeyView &b) const noexcept {
    return a.hash == b.hash && SpanEqual(a.types, b.types);
  }
};

/// Compact inline-first transition edge table: stores up to 8 edges inline in
/// one cache line with zero heap allocations, spilling to a flat vector only
/// for high-degree archetypes.
struct ArchetypeEdgeTable {
  struct Edge {
    ComponentId component = kInvalidComponentId;
    u32 target = 0u;
  };

  static constexpr u32 kInlineCapacity = 8u;

  std::array<Edge, kInlineCapacity> inline_edges{};
  std::vector<Edge> heap_edges;
  u32 count = 0u;

  [[nodiscard]] MOSAIC_INLINE u32 Find(ComponentId id) const noexcept {
    const Edge *ptr = heap_edges.empty() ? inline_edges.data() : heap_edges.data();
    for (u32 i = 0u; i < count; ++i) {
      if (ptr[i].component == id)
        return ptr[i].target;
    }
    return U32_MAX;
  }

  void Set(ComponentId id, u32 target) {
    Edge *ptr = heap_edges.empty() ? inline_edges.data() : heap_edges.data();
    for (u32 i = 0u; i < count; ++i) {
      if (ptr[i].component == id) {
        ptr[i].target = target;
        return;
      }
    }
    if (heap_edges.empty() && count < kInlineCapacity) {
      inline_edges[count++] = Edge{id, target};
      return;
    }
    if (heap_edges.empty()) {
      heap_edges.reserve(kInlineCapacity * 2u);
      for (u32 i = 0u; i < count; ++i)
        heap_edges.push_back(inline_edges[i]);
    }
    heap_edges.push_back(Edge{id, target});
    ++count;
  }

  void Erase(ComponentId id) noexcept {
    Edge *ptr = heap_edges.empty() ? inline_edges.data() : heap_edges.data();
    for (u32 i = 0u; i < count; ++i) {
      if (ptr[i].component == id) {
        ptr[i] = ptr[count - 1u];
        --count;
        if (!heap_edges.empty())
          heap_edges.pop_back();
        return;
      }
    }
  }

  template <typename Pred> void EraseIf(Pred &&pred) noexcept {
    Edge *ptr = heap_edges.empty() ? inline_edges.data() : heap_edges.data();
    u32 i = 0u;
    while (i < count) {
      if (pred(ptr[i])) {
        ptr[i] = ptr[count - 1u];
        --count;
        if (!heap_edges.empty())
          heap_edges.pop_back();
      } else {
        ++i;
      }
    }
  }

  void Clear() noexcept {
    count = 0u;
    heap_edges.clear();
  }
};

/// One SoA archetype table holding all entities with the exact sorted set
/// `types`, plus per-archetype max_changed_tick_ for O(1) skip of unchanged
/// archetypes during change-detection queries.
struct Archetype {
  u32 id = 0u;
  std::vector<ComponentId> types;       // sorted unique ComponentIds
  std::vector<Entity> entities;         // parallel to every column
  std::vector<ArchetypeColumn> columns; // parallel 1:1 to types
  ArchetypeEdgeTable add_edges;
  ArchetypeEdgeTable remove_edges;
  std::atomic<u32> max_changed_tick_{0u};
  bool retired = false;

  Archetype() = default;
  Archetype(const Archetype &) = delete;
  Archetype &operator=(const Archetype &) = delete;

  Archetype(Archetype &&other) noexcept
      : id(other.id), types(std::move(other.types)), entities(std::move(other.entities)),
        columns(std::move(other.columns)), add_edges(std::move(other.add_edges)),
        remove_edges(std::move(other.remove_edges)),
        max_changed_tick_(other.max_changed_tick_.load(std::memory_order_acquire)),
        retired(other.retired) {
    other.max_changed_tick_.store(0u, std::memory_order_release);
  }

  Archetype &operator=(Archetype &&other) noexcept {
    if (this == &other)
      return *this;
    id = other.id;
    types = std::move(other.types);
    entities = std::move(other.entities);
    columns = std::move(other.columns);
    add_edges = std::move(other.add_edges);
    remove_edges = std::move(other.remove_edges);
    max_changed_tick_.store(other.max_changed_tick_.load(std::memory_order_acquire),
                            std::memory_order_release);
    retired = other.retired;
    other.max_changed_tick_.store(0u, std::memory_order_release);
    return *this;
  }

  [[nodiscard]] MOSAIC_INLINE u32 Count() const noexcept {
    return static_cast<u32>(entities.size());
  }

  [[nodiscard]] MOSAIC_INLINE bool Empty() const noexcept { return entities.empty(); }

  [[nodiscard]] MOSAIC_INLINE u32 MaxChangedTick() const noexcept {
    return max_changed_tick_.load(std::memory_order_acquire);
  }

  [[nodiscard]] MOSAIC_INLINE std::atomic<u32> *MaxChangedTickPtr() noexcept {
    return &max_changed_tick_;
  }

  void ClampChangeTicks(u32 now) noexcept {
    for (ArchetypeColumn &column : columns)
      column.ClampChangeTicks(now);
    max_changed_tick_.store(ClampChangeTick(max_changed_tick_.load(), now));
  }

  MOSAIC_INLINE void NotifyChanged(u32 tick) noexcept {
    UpdateMaxChangedTick(max_changed_tick_, tick);
  }

  /// Returns the column index for `comp_id`, or U32_MAX if absent.
  /// Linear scan over compact sorted u32s stays in 1 cache line for typical
  /// sizes.
  [[nodiscard]] MOSAIC_INLINE u32 FindColumn(ComponentId comp_id) const noexcept {
    const u32 n = static_cast<u32>(types.size());
    if (n <= 16u) {
      for (u32 i = 0; i < n; ++i) {
        if (types[i] == comp_id)
          return i;
        if (types[i] > comp_id)
          return U32_MAX;
      }
      return U32_MAX;
    }
    const auto it = std::lower_bound(types.begin(), types.end(), comp_id);
    if (it != types.end() && *it == comp_id)
      return static_cast<u32>(it - types.begin());
    return U32_MAX;
  }

  [[nodiscard]] MOSAIC_INLINE bool Has(ComponentId comp_id) const noexcept {
    return FindColumn(comp_id) != U32_MAX;
  }
};

} // namespace mosaic::ecs::detail
