#pragma once

#include <span>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/entity.hpp>

namespace mosaic::ecs {

struct EntityPool {
  Entity Create() {
    EnsureGrowth(alive_, alive_.size() + 1u);

    Entity e = {};
    if (!free_indices_.empty()) {
      const u32 index = free_indices_.back();
      if (index >= static_cast<u32>(alive_index_.size())) {
        alive_index_.resize(static_cast<size_t>(index) + 1u, U32_MAX);
      }
      free_indices_.pop_back();
      e.index = index;
      e.version = versions_[e.index];
    } else {
      const size_t next_size = versions_.size() + 1u;
      EnsureGrowth(versions_, next_size);
      EnsureGrowth(alive_index_, next_size);
      if (alive_index_.size() < versions_.size()) {
        alive_index_.resize(versions_.size(), U32_MAX);
      }
      e.index = static_cast<u32>(versions_.size());
      versions_.push_back(0u);
      alive_index_.push_back(U32_MAX); // placeholder; overwritten below
      e.version = 0u;
    }

    alive_index_[e.index] = static_cast<u32>(alive_.size());
    alive_.push_back(e);
    return e;
  }

  void Destroy(Entity e) {
    if (!IsValid(e)) [[unlikely]]
      return;
    // Pre-reserve before mutating versions_/alive_ so allocation failure
    // leaves the pool state completely intact.
    EnsureGrowth(free_indices_, free_indices_.size() + 1u);

    ++versions_[e.index];
    free_indices_.push_back(e.index);

    const u32 slot = alive_index_[e.index];
    const Entity last = alive_.back();
    alive_[slot] = last;
    alive_index_[last.index] = slot;
    alive_.pop_back();
    alive_index_[e.index] = U32_MAX;
  }

  [[nodiscard]] MOSAIC_INLINE bool IsValid(Entity e) const noexcept {
    return e.IsValid() && e.index < versions_.size() && versions_[e.index] == e.version &&
           alive_index_[e.index] != U32_MAX;
  }

  [[nodiscard]] MOSAIC_INLINE Entity At(u32 index) const noexcept {
    if (index >= alive_index_.size())
      return InvalidEntity;
    const u32 slot = alive_index_[index];
    if (slot == U32_MAX || slot >= alive_.size())
      return InvalidEntity;
    return alive_[slot];
  }

  [[nodiscard]] MOSAIC_INLINE u64 Count() const noexcept { return alive_.size(); }
  [[nodiscard]] MOSAIC_INLINE std::span<const Entity> Entities() const noexcept { return alive_; }

  MOSAIC_INLINE void Reserve(u64 n) {
    versions_.reserve(n);
    free_indices_.reserve(n);
    alive_.reserve(n);
    alive_index_.reserve(n);
  }

  /// Invalidate every live handle while retaining allocation capacity. Component
  /// storage is cleared by ecs::World alongside this pool.
  void Clear() {
    // Pre-reserve before mutating any state so allocation failure leaves the
    // pool untouched.
    free_indices_.reserve(versions_.size());
    free_indices_.clear();
    for (u32 index = 0; index < static_cast<u32>(versions_.size()); ++index) {
      ++versions_[index];
      alive_index_[index] = U32_MAX;
      free_indices_.push_back(index);
    }
    alive_.clear();
  }

private:
  template <typename T> static void EnsureGrowth(std::vector<T> &vec, size_t min_capacity) {
    if (vec.capacity() >= min_capacity)
      return;
    const size_t doubled = vec.capacity() == 0u ? 16u : vec.capacity() * 2u;
    vec.reserve(doubled >= min_capacity ? doubled : min_capacity);
  }

  std::vector<u32> versions_;
  std::vector<u32> free_indices_;
  std::vector<Entity> alive_;
  std::vector<u32> alive_index_;
};

} // namespace mosaic::ecs
