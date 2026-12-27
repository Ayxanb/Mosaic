#pragma once

// Thread-safe, generational-handle typed asset cache with in-flight load
// deduplication and optional LRU byte-budget eviction.
// Header-only and 100% vendor-free so both engine modules and consumers can
// cache decoded CPU or GPU assets keyed by virtual path without pulling in
// serialization or decoding libraries.

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>

namespace mosaic::assets {

/// Read-only shared ownership of a cached asset. The payload stays alive and unchanged while the
/// lease exists, whatever happens to the cache.
template <typename T> class AssetLease {
public:
  AssetLease() noexcept = default;
  AssetLease(std::nullptr_t) noexcept {}
  explicit AssetLease(std::shared_ptr<const T> ptr) noexcept : ptr_(std::move(ptr)) {}

  AssetLease(const AssetLease &) noexcept = default;
  AssetLease &operator=(const AssetLease &) noexcept = default;
  AssetLease(AssetLease &&) noexcept = default;
  AssetLease &operator=(AssetLease &&) noexcept = default;
  ~AssetLease() = default;

  [[nodiscard]] const T *get() const noexcept { return ptr_.get(); }
  [[nodiscard]] const T *operator->() const noexcept { return ptr_.get(); }
  [[nodiscard]] const T &operator*() const noexcept { return *ptr_; }
  [[nodiscard]] explicit operator bool() const noexcept { return ptr_ != nullptr; }

  void reset() noexcept { ptr_.reset(); }
  [[nodiscard]] long use_count() const noexcept { return ptr_.use_count(); }

  [[nodiscard]] friend bool operator==(const AssetLease &lease, std::nullptr_t) noexcept {
    return lease.ptr_ == nullptr;
  }

private:
  std::shared_ptr<const T> ptr_;
};

/// Typed cache keyed by virtual path, with reference-counted generational handles and optional LRU
/// eviction by a caller-reported byte size. All members are thread-safe. Keys are compared as
/// given, without path normalization.
template <typename Tag, typename T> class AssetCache {
public:
  using Handle = mosaic::Handle<Tag>;
  using Lease = AssetLease<T>;

  AssetCache() = default;
  AssetCache(const AssetCache &) = delete;
  AssetCache &operator=(const AssetCache &) = delete;
  AssetCache(AssetCache &&) = delete;
  AssetCache &operator=(AssetCache &&) = delete;
  ~AssetCache() = default;

  /// 0, the default, evicts an entry as soon as its last reference is released. Otherwise released
  /// entries stay cached and are evicted oldest first once TotalBytes exceeds the budget;
  /// referenced entries are never evicted, so the total can exceed it.
  void SetByteBudget(u64 max_bytes) {
    std::vector<std::shared_ptr<T>> evicted;
    {
      std::unique_lock<std::shared_mutex> lock(mutex_);
      byte_budget_ = max_bytes;
      if (byte_budget_ == 0ull) {
        EvictAllDormantLocked(evicted);
      } else if (total_bytes_ > byte_budget_) {
        EvictToBudgetLocked(byte_budget_, evicted);
      }
    }
  }

  [[nodiscard]] u64 ByteBudget() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return byte_budget_;
  }

  /// Sum of the byte_size values of resident entries.
  [[nodiscard]] u64 TotalBytes() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return total_bytes_;
  }

  /// Evicts unreferenced entries, least recently used first, until TotalBytes <= target_bytes or
  /// none remain. Returns the number evicted.
  u32 EvictToBudget(u64 target_bytes) {
    std::vector<std::shared_ptr<T>> evicted;
    u32 count = 0u;
    {
      std::unique_lock<std::shared_mutex> lock(mutex_);
      count = EvictToBudgetLocked(target_bytes, evicted);
    }
    return count;
  }

  /// Adds one reference to the entry for `virtual_path`, loading it with `loader(virtual_path)`
  /// (returning Result<T>) if needed. The loader runs outside the lock, once for concurrent misses
  /// on a path; `byte_size` applies only to that load. A loader error is returned to its own caller
  /// and not cached, so a waiting caller then runs its own loader.
  /// A loader that throws counts as a failed load. It must not request the same path from this
  /// cache.
  template <typename LoaderFn>
  [[nodiscard]] Result<Handle> GetOrLoad(std::string_view virtual_path, LoaderFn &&loader,
                                         u64 byte_size = 0ull) {
    std::string key(virtual_path);
    std::shared_ptr<InFlightLoad> my_load;

    {
      std::unique_lock<std::shared_mutex> lock(mutex_);
      for (;;) {
        const auto it = path_to_slot_.find(key);
        if (it != path_to_slot_.end()) {
          Slot &slot = slots_[it->second];
          if (slot.occupied) {
            if (slot.refcount == 0u) {
              ++live_count_;
            }
            ++slot.refcount;
            slot.last_used.store(NextClock(), std::memory_order_relaxed);
            return Handle{it->second, slot.version};
          }
        }

        const auto fl_it = in_flight_.find(key);
        if (fl_it != in_flight_.end()) {
          std::shared_ptr<InFlightLoad> leader = fl_it->second;
          leader->cv.wait(lock, [&leader]() { return leader->done; });
          continue;
        }

        my_load = std::make_shared<InFlightLoad>();
        in_flight_.emplace(key, my_load);
        break;
      }
    }

    // Releases the waiters however the load ends, a loader that throws included. Declared before
    // the lock below so that it runs with the cache unlocked.
    const InFlightGuard finish{*this, virtual_path, my_load};
    Result<T> loaded = std::forward<LoaderFn>(loader)(virtual_path);
    if (!loaded.has_value()) {
      return std::unexpected(std::move(loaded.error()));
    }
    auto asset = std::make_shared<T>(std::move(*loaded));

    std::vector<std::shared_ptr<T>> evicted;
    std::unique_lock<std::shared_mutex> lock(mutex_);
    u32 slot_index = U32_MAX;
    if (!free_list_.empty()) {
      slot_index = free_list_.back();
      free_list_.pop_back();
    } else {
      if (slots_.size() >= static_cast<std::size_t>(U32_MAX)) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument, "AssetCache slot capacity exceeded"});
      }
      slot_index = static_cast<u32>(slots_.size());
      slots_.emplace_back();
    }

    Slot &slot = slots_[slot_index];
    slot.asset = std::move(asset);
    slot.path = std::move(key);
    slot.byte_size = byte_size;
    slot.refcount = 1u;
    slot.occupied = true;
    // Invalidated while loading: this caller keeps what it asked for, nobody else finds it.
    slot.mapped = !my_load->stale;
    slot.last_used.store(NextClock(), std::memory_order_relaxed);
    if (slot.mapped) {
      path_to_slot_[slot.path] = slot_index;
    }
    ++live_count_;
    total_bytes_ += byte_size;

    const Handle out_handle{slot_index, slot.version};
    if (byte_budget_ > 0ull && total_bytes_ > byte_budget_) {
      EvictToBudgetLocked(byte_budget_, evicted);
    }
    return out_handle;
  }

  /// Empty lease for a stale, released or unknown handle. Does not add a handle reference.
  [[nodiscard]] AssetLease<T> Get(Handle h) const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    if (!h.IsValid() || h.index >= slots_.size()) {
      return AssetLease<T>{};
    }
    const Slot &slot = slots_[h.index];
    if (!slot.occupied || slot.refcount == 0u || slot.version != h.version) {
      return AssetLease<T>{};
    }
    slot.last_used.store(NextClock(), std::memory_order_relaxed);
    return AssetLease<T>{slot.asset};
  }

  /// Copies the asset, runs `edit` on the copy outside the lock and publishes it under the same
  /// handle; earlier leases keep the old value. Returns false if the handle is stale or the entry
  /// was replaced meanwhile. The recorded byte size does not change.
  template <class Fn> [[nodiscard]] bool Update(Handle h, Fn &&edit) {
    auto lease = Get(h);
    if (!lease)
      return false;
    auto next = std::make_shared<T>(*lease);
    std::invoke(std::forward<Fn>(edit), *next);
    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (h.index >= slots_.size())
      return false;
    auto &slot = slots_[h.index];
    if (!slot.occupied || slot.refcount == 0u || slot.version != h.version ||
        slot.asset.get() != lease.get())
      return false;
    slot.asset = std::move(next);
    slot.last_used.store(NextClock(), std::memory_order_relaxed);
    return true;
  }

  /// Drops one reference; false for a stale handle. With a byte budget, releasing the last
  /// reference keeps the payload cached but invalidates `h`.
  bool Release(Handle h) {
    std::vector<std::shared_ptr<T>> evicted;
    {
      std::unique_lock<std::shared_mutex> lock(mutex_);
      if (!h.IsValid() || h.index >= slots_.size()) {
        return false;
      }
      Slot &slot = slots_[h.index];
      if (!slot.occupied || slot.version != h.version || slot.refcount == 0u) {
        return false;
      }

      --slot.refcount;
      if (slot.refcount == 0u) {
        --live_count_;
        if (byte_budget_ == 0ull || !slot.mapped) {
          EvictSlotLocked(h.index, evicted);
        } else {
          BumpVersion(slot.version);
          slot.last_used.store(NextClock(), std::memory_order_relaxed);
          if (total_bytes_ > byte_budget_) {
            EvictToBudgetLocked(byte_budget_, evicted);
          }
        }
      }
    }
    return true;
  }

  /// Unmaps `virtual_path` so the next GetOrLoad reloads it; live handles keep the old payload
  /// until released. A load still in flight is unmapped too: its caller gets the result, which is
  /// not cached. False if the path is neither mapped nor loading.
  bool Invalidate(std::string_view virtual_path) {
    std::vector<std::shared_ptr<T>> evicted;
    {
      std::unique_lock<std::shared_mutex> lock(mutex_);
      bool loading = false;
      if (const auto load = in_flight_.find(virtual_path); load != in_flight_.end()) {
        load->second->stale = true;
        in_flight_.erase(load);
        loading = true;
      }
      const auto it = path_to_slot_.find(virtual_path);
      if (it == path_to_slot_.end()) {
        return loading;
      }
      const u32 slot_index = it->second;
      path_to_slot_.erase(it);
      if (slot_index < slots_.size()) {
        slots_[slot_index].mapped = false;
        if (slots_[slot_index].occupied && slots_[slot_index].refcount == 0u) {
          EvictSlotLocked(slot_index, evicted);
        }
      }
    }
    return true;
  }

  /// Entries with at least one reference.
  [[nodiscard]] u32 LiveCount() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return live_count_;
  }

  /// Resident entries, referenced or dormant.
  [[nodiscard]] u32 CachedCount() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return static_cast<u32>(slots_.size() - free_list_.size());
  }

  /// Evicts everything and makes every issued handle stale. Outstanding leases stay valid.
  void Clear() {
    std::vector<std::shared_ptr<T>> evicted;
    {
      std::unique_lock<std::shared_mutex> lock(mutex_);
      for (auto &[key, load] : in_flight_)
        load->stale = true;
      in_flight_.clear();
      path_to_slot_.clear();
      free_list_.clear();
      free_list_.reserve(slots_.size());
      evicted.reserve(slots_.size());
      for (u32 i = 0u; i < static_cast<u32>(slots_.size()); ++i) {
        Slot &slot = slots_[i];
        if (slot.occupied) {
          evicted.push_back(std::move(slot.asset));
          slot.path.clear();
          slot.byte_size = 0ull;
          slot.refcount = 0u;
          slot.occupied = false;
          slot.mapped = false;
          BumpVersion(slot.version);
        }
        free_list_.push_back(i);
      }
      live_count_ = 0u;
      total_bytes_ = 0ull;
    }
  }

private:
  struct InFlightLoad {
    std::condition_variable_any cv;
    bool done = false;
    bool stale = false;
  };

  struct InFlightGuard {
    AssetCache &cache;
    std::string_view path;
    const std::shared_ptr<InFlightLoad> &load;
    ~InFlightGuard() {
      std::unique_lock<std::shared_mutex> lock(cache.mutex_);
      const auto it = cache.in_flight_.find(path);
      if (it != cache.in_flight_.end() && it->second == load) {
        cache.in_flight_.erase(it);
      }
      load->done = true;
      load->cv.notify_all();
    }
  };

  struct Slot {
    std::shared_ptr<T> asset;
    std::string path;
    u64 byte_size = 0ull;
    mutable std::atomic<u64> last_used{0ull};
    u32 version = 1u;
    u32 refcount = 0u;
    bool occupied = false;
    bool mapped = false;

    Slot() = default;
    Slot(Slot &&other) noexcept
        : asset(std::move(other.asset)), path(std::move(other.path)), byte_size(other.byte_size),
          last_used(other.last_used.load(std::memory_order_relaxed)), version(other.version),
          refcount(other.refcount), occupied(other.occupied), mapped(other.mapped) {}
    Slot &operator=(Slot &&other) noexcept {
      if (this != &other) {
        asset = std::move(other.asset);
        path = std::move(other.path);
        byte_size = other.byte_size;
        last_used.store(other.last_used.load(std::memory_order_relaxed), std::memory_order_relaxed);
        version = other.version;
        refcount = other.refcount;
        occupied = other.occupied;
        mapped = other.mapped;
      }
      return *this;
    }
  };

  [[nodiscard]] u64 NextClock() const noexcept {
    return access_clock_.fetch_add(1ull, std::memory_order_relaxed) + 1ull;
  }

  static constexpr void BumpVersion(u32 &version) noexcept {
    ++version;
    if (version == 0u) {
      version = 1u;
    }
  }

  void EvictSlotLocked(u32 slot_index, std::vector<std::shared_ptr<T>> &evicted) {
    Slot &slot = slots_[slot_index];
    if (!slot.occupied) {
      return;
    }
    if (slot.mapped) {
      const auto it = path_to_slot_.find(slot.path);
      if (it != path_to_slot_.end() && it->second == slot_index) {
        path_to_slot_.erase(it);
      }
    }
    total_bytes_ = (total_bytes_ >= slot.byte_size) ? (total_bytes_ - slot.byte_size) : 0ull;
    evicted.push_back(std::move(slot.asset));
    slot.path.clear();
    slot.byte_size = 0ull;
    slot.occupied = false;
    slot.mapped = false;
    BumpVersion(slot.version);
    free_list_.push_back(slot_index);
  }

  void EvictAllDormantLocked(std::vector<std::shared_ptr<T>> &evicted) {
    for (u32 i = 0u; i < static_cast<u32>(slots_.size()); ++i) {
      if (slots_[i].occupied && slots_[i].refcount == 0u) {
        EvictSlotLocked(i, evicted);
      }
    }
  }

  u32 EvictToBudgetLocked(u64 target_bytes, std::vector<std::shared_ptr<T>> &evicted) {
    u32 evicted_count = 0u;
    while (total_bytes_ > target_bytes) {
      u32 victim = U32_MAX;
      u64 oldest_tick = std::numeric_limits<u64>::max();
      for (u32 i = 0u; i < static_cast<u32>(slots_.size()); ++i) {
        const Slot &slot = slots_[i];
        if (!slot.occupied || slot.refcount > 0u) {
          continue;
        }
        const u64 tick = slot.last_used.load(std::memory_order_relaxed);
        if (tick < oldest_tick) {
          oldest_tick = tick;
          victim = i;
        }
      }
      if (victim == U32_MAX) {
        break;
      }
      EvictSlotLocked(victim, evicted);
      ++evicted_count;
    }
    return evicted_count;
  }

  mutable std::shared_mutex mutex_;
  mutable std::atomic<u64> access_clock_{0ull};
  std::vector<Slot> slots_;
  std::vector<u32> free_list_;
  base::StringMap<u32> path_to_slot_;
  base::StringMap<std::shared_ptr<InFlightLoad>> in_flight_;
  u32 live_count_ = 0u;
  u64 total_bytes_ = 0ull;
  u64 byte_budget_ = 0ull;
};

} // namespace mosaic::assets
