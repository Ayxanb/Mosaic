#pragma once

#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/ecs/detail/sparse_set.hpp>

namespace mosaic::ecs {

using ComponentId = u32;

/// The sparse sets of one World's Sparse-mode components, indexed by ComponentId. Not thread-safe.
class ComponentStorage {
public:
  ComponentStorage() = default;
  ComponentStorage(const ComponentStorage &) = delete;
  ComponentStorage &operator=(const ComponentStorage &) = delete;
  ComponentStorage(ComponentStorage &&) noexcept = default;
  ComponentStorage &operator=(ComponentStorage &&) noexcept = default;

  /// `id` must be T's id. One that already stands for a type of another layout is fatal.
  template <typename T> SparseSet<T> &GetOrCreate(ComponentId id) {
    EnsureSlot(id);
    if (!arrays_[id])
      arrays_[id] = std::make_unique<SparseSet<T>>();
    MOSAIC_CHECK(arrays_[id]->element_size == sizeof(T) && arrays_[id]->element_align == alignof(T),
                 "Two component types share an id: rename one of them");
    return *static_cast<SparseSet<T> *>(arrays_[id].get());
  }

  template <typename T> SparseSet<T> *TryGet(ComponentId id) noexcept {
    return id < arrays_.size() && arrays_[id] ? static_cast<SparseSet<T> *>(arrays_[id].get())
                                              : nullptr;
  }

  template <typename T> const SparseSet<T> *TryGet(ComponentId id) const noexcept {
    return id < arrays_.size() && arrays_[id] ? static_cast<const SparseSet<T> *>(arrays_[id].get())
                                              : nullptr;
  }

  [[nodiscard]] BaseSparseSet *Base(ComponentId id) noexcept {
    return id < arrays_.size() ? arrays_[id].get() : nullptr;
  }

  [[nodiscard]] const BaseSparseSet *Base(ComponentId id) const noexcept {
    return id < arrays_.size() ? arrays_[id].get() : nullptr;
  }

  /// Swaps in an equivalent set for one that exists.
  void Replace(ComponentId id, std::unique_ptr<BaseSparseSet> set) noexcept {
    if (id < arrays_.size() && arrays_[id])
      arrays_[id] = std::move(set);
  }

  /// Destroys the set of `id`.
  void Reset(ComponentId id) {
    if (id < arrays_.size()) {
      arrays_[id].reset();
    }
  }

  void Clear() noexcept {
    for (auto &array : arrays_)
      array.reset();
  }

  void ClampChangeTicks(u32 now) noexcept {
    for (const auto &array : arrays_)
      if (array)
        array->ClampChangeTicks(now);
  }

  void RemoveEntity(Entity entity) noexcept {
    for (const auto &array : arrays_)
      if (array)
        array->Remove(entity.index);
  }

  /// Takes over every component of `source`; `moved` holds the owner here for each entity index
  /// there.
  void MoveAllFrom(ComponentStorage &source, std::span<const Entity> moved, u32 tick) {
    for (size_t id = 0u; id < source.arrays_.size(); ++id) {
      if (!source.arrays_[id] || source.arrays_[id]->size() == 0u)
        continue;
      EnsureSlot(static_cast<ComponentId>(id));
      source.arrays_[id]->MoveAllTo(arrays_[id], moved, tick);
    }
  }

  /// Deep copy; fails when a component type cannot be copied.
  [[nodiscard]] Result<ComponentStorage> Clone() const {
    ComponentStorage copy;
    copy.arrays_.resize(arrays_.size());
    for (size_t index = 0; index < arrays_.size(); ++index) {
      if (arrays_[index]) {
        Result<std::unique_ptr<BaseSparseSet>> cloned = arrays_[index]->Clone();
        if (!cloned)
          return std::unexpected(std::move(cloned.error()));
        copy.arrays_[index] = std::move(*cloned);
      }
    }
    return copy;
  }

  [[nodiscard]] bool Empty() const noexcept { return arrays_.empty(); }
  [[nodiscard]] u64 TypeCount() const noexcept { return arrays_.size(); }

private:
  void EnsureSlot(ComponentId id) {
    const size_t needed = static_cast<size_t>(id) + 1u;
    if (arrays_.size() < needed)
      arrays_.resize(needed);
  }

  std::vector<std::unique_ptr<BaseSparseSet>> arrays_;
};

} // namespace mosaic::ecs
