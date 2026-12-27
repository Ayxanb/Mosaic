#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <mosaic/base/type_id.hpp>
#include <unordered_map>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/registry_freeze.hpp>
#include <mosaic/ecs/resource_id.hpp>

namespace mosaic::ecs {

/// The one resource store systems see: lookups check resources registered here, then the services
/// of the bound App.
///
/// Lookups may run concurrently with each other and with registration of other types, but not with
/// removal or replacement of the type looked up. Registering while the registries are frozen, or
/// more than kMaxResources resource types, is fatal.
class ResourceContext {
public:
  /// Finds a service by type in `owner`; returns null when absent.
  using ServiceLookup = void *(*)(const void *owner, mosaic::TypeId type) noexcept;

  static constexpr u32 kMaxResources = 1024u;

  ResourceContext() = default;
  ~ResourceContext() { Clear(); }
  ResourceContext(const ResourceContext &) = delete;
  ResourceContext &operator=(const ResourceContext &) = delete;

  /// Constructs an owned T, replacing any registration of T. Destroyed on removal,
  /// RemoveModule(owner_module) or Clear().
  template <typename T, typename... Args> T &Add(u16 owner_module, Args &&...args) {
    static_assert(std::is_same_v<T, std::remove_cv_t<T>>, "Add<T> requires an unqualified T");
    auto value = std::make_unique<T>(std::forward<Args>(args)...);
    InsertSlot(
        ResourceIdFor<T>(), mosaic::TypeIdOf<std::remove_cv_t<T>>(), value.get(), value.get(),
        [](void *p) { delete static_cast<T *>(p); }, owner_module);
    return *value.release();
  }

  /// Registers a caller-owned resource, replacing any registration of T. A const registration
  /// permits only const access.
  template <typename T> void Set(T *resource, u16 owner_module = kEngineModuleId) {
    void *writable = nullptr;
    if constexpr (!std::is_const_v<T>)
      writable = resource;
    InsertSlot(ResourceIdFor<std::remove_const_t<T>>(), mosaic::TypeIdOf<std::remove_cv_t<T>>(),
               writable, resource, nullptr, owner_module);
  }

  /// Binds (or, with nulls, unbinds) the fallback service owner, which must outlive the binding.
  /// Not synchronized with concurrent lookups.
  void BindServices(ServiceLookup lookup, const void *owner) noexcept {
    service_lookup_ = lookup;
    service_owner_ = owner;
  }

  /// The registered resource or App service, or null. Also null when T is non-const but was
  /// registered const.
  template <typename T> [[nodiscard]] T *TryGet() noexcept {
    const ResourceId id = ResourceIdFor<std::remove_const_t<T>>();
    // Lock-free: the slot array never moves and each pointer is published atomically.
    if (id < kMaxResources) {
      if (const void *readable = slots_[id].readable.load(std::memory_order_acquire)) {
        if constexpr (std::is_const_v<T>)
          return static_cast<T *>(readable);
        else
          return static_cast<T *>(slots_[id].writable.load(std::memory_order_acquire));
      }
    }
    return static_cast<T *>(FindService(mosaic::TypeIdOf<std::remove_cv_t<T>>()));
  }

  template <typename T> [[nodiscard]] const T *TryGet() const noexcept {
    const ResourceId id = ResourceIdFor<std::remove_const_t<T>>();
    if (id < kMaxResources) {
      if (const void *readable = slots_[id].readable.load(std::memory_order_acquire))
        return static_cast<const T *>(readable);
    }
    return static_cast<const T *>(FindService(mosaic::TypeIdOf<std::remove_cv_t<T>>()));
  }

  /// Like TryGet(), but absence is fatal.
  template <typename T> [[nodiscard]] T &Get() {
    T *resource = TryGet<T>();
    MOSAIC_CHECK(resource != nullptr, "ResourceContext::Get: resource type not registered");
    return *resource;
  }

  /// Drops the registration of T, destroying an owned instance. App services are unaffected.
  template <typename T> void Remove() noexcept {
    PendingDelete pending{};
    {
      std::lock_guard lock(mutex_);
      const mosaic::TypeId key(mosaic::TypeIdOf<std::remove_cv_t<T>>());
      const auto it = index_.find(key);
      if (it == index_.end())
        return;
      pending = DropSlotLocked(it->second);
    }
    if (pending.deleter)
      pending.deleter(pending.ptr);
  }

  /// Drops every registration owned by `module_id`; must run before that module's library is
  /// unloaded, since owned deleters are its code. A no-op for permanent modules.
  void RemoveModule(u16 module_id) {
    if (IsPermanentModule(module_id))
      return;
    std::vector<PendingDelete> pending;
    {
      std::lock_guard lock(mutex_);
      for (u32 i = 0; i < metas_.size();) {
        if (metas_[i].owner_module == module_id) {
          PendingDelete item = DropSlotLocked(i);
          if (item.deleter)
            pending.push_back(item);
        } else {
          ++i;
        }
      }
    }
    for (auto it = pending.rbegin(); it != pending.rend(); ++it)
      it->deleter(it->ptr);
  }

  /// Drops every registration, destroying owned resources in reverse registration order outside the
  /// lock so destructors may safely query or mutate the context without UAF or deadlock.
  void Clear() noexcept {
    std::vector<PendingDelete> pending;
    {
      std::lock_guard lock(mutex_);
      pending.reserve(metas_.size());
      for (const SlotMeta &m : metas_) {
        void *writable = slots_[m.id].writable.exchange(nullptr, std::memory_order_acq_rel);
        slots_[m.id].readable.store(nullptr, std::memory_order_release);
        if (m.deleter)
          pending.push_back(PendingDelete{writable, m.deleter});
      }
      for (auto &slot : slots_) {
        slot.writable.store(nullptr, std::memory_order_release);
        slot.readable.store(nullptr, std::memory_order_release);
      }
      index_.clear();
      metas_.clear();
    }
    for (auto it = pending.rbegin(); it != pending.rend(); ++it)
      it->deleter(it->ptr);
  }

private:
  struct PendingDelete {
    void *ptr = nullptr;
    void (*deleter)(void *) = nullptr;
  };

  [[nodiscard]] void *FindService(mosaic::TypeId type) const noexcept {
    return service_lookup_ != nullptr ? service_lookup_(service_owner_, type) : nullptr;
  }

  struct SlotMeta {
    u32 id = 0;
    mosaic::TypeId type = mosaic::TypeIdOf<void>();
    void (*deleter)(void *) = nullptr;
    u16 owner_module = kEngineModuleId;
  };

  // Registration-time mutation; replaces any existing slot of the same type.
  void InsertSlot(ResourceId id, const mosaic::TypeId &type, void *writable, const void *readable,
                  void (*deleter)(void *), u16 owner_module) {
    MOSAIC_CHECK(!RegistriesFrozen(), "ecs::ResourceContext: resource registration after the "
                                      "registries froze - all "
                                      "resources must register in the registration phase or a "
                                      "reload quiescence window");
    MOSAIC_CHECK(id < kMaxResources, "ecs::ResourceContext: too many resource types");
    PendingDelete replaced{};
    {
      std::lock_guard lock(mutex_);
      if (metas_.size() == metas_.capacity())
        metas_.reserve(metas_.capacity() ? metas_.capacity() * 2 : 16);
      // Replace semantics: drop the previous registration of this type first.
      const auto existing = index_.find(type);
      if (existing != index_.end())
        replaced = DropSlotLocked(existing->second);
      const u32 meta_index = static_cast<u32>(metas_.size());
      index_.emplace(type, meta_index);
      metas_.push_back(SlotMeta{id, type, deleter, owner_module});
      slots_[id].writable.store(writable, std::memory_order_release);
      slots_[id].readable.store(readable, std::memory_order_release);
    }
    if (replaced.deleter)
      replaced.deleter(replaced.ptr);
  }

  // Keep the metadata dense and repair the moved entry's index. Resource ids
  // and the published slot array never change when registrations are removed.
  //
  [[nodiscard]] PendingDelete DropSlotLocked(u32 meta_index) noexcept {
    const SlotMeta m = metas_[meta_index];
    void *writable = slots_[m.id].writable.exchange(nullptr, std::memory_order_acq_rel);
    slots_[m.id].readable.store(nullptr, std::memory_order_release);
    index_.erase(m.type);
    if (meta_index + 1 != metas_.size()) {
      metas_[meta_index] = metas_.back();
      index_.find(metas_[meta_index].type)->second = meta_index;
    }
    metas_.pop_back();
    return PendingDelete{writable, m.deleter};
  }

  // Hot-path slot array: index = ResourceId, value = published pointer. Fixed, so that lookups
  // never race with a registration growing it.
  struct Slot {
    std::atomic<void *> writable{nullptr};
    std::atomic<const void *> readable{nullptr};
  };
  std::array<Slot, kMaxResources> slots_{};
  // Registration bookkeeping (mutex-guarded).
  std::unordered_map<mosaic::TypeId, u32> index_;
  std::vector<SlotMeta> metas_;
  mutable std::mutex mutex_;
  ServiceLookup service_lookup_ = nullptr;
  const void *service_owner_ = nullptr;
};

} // namespace mosaic::ecs
