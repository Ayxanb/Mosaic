#include <mosaic/ecs/asset_guid.hpp>
#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/event_queue.hpp>
#include <mosaic/ecs/registry_freeze.hpp>
#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/resource_id.hpp>
#include <mosaic/ecs/world.hpp>

#include <atomic>
#include <mutex>
#include <random>
#include <unordered_map>

namespace mosaic::ecs {

/* The one registration-phase gate. Written by the host on the main thread
   (FreezeRegistries / RegistryQuiescenceScope); read atomically by every
   registration entry point, including lazy
   ComponentIdFor<T>()/ResourceIdFor<T>() first touches that can originate on a
   worker thread. */
namespace {
std::atomic<bool> g_registries_frozen{false};
} /* namespace */

namespace detail {
u64 NextWorldInstanceId() noexcept {
  static std::atomic<u64> next_id{1u};
  return next_id.fetch_add(1u, std::memory_order_relaxed);
}
} /* namespace detail */

void FreezeRegistries() noexcept { g_registries_frozen.store(true, std::memory_order_release); }
void UnfreezeRegistries() noexcept { g_registries_frozen.store(false, std::memory_order_release); }
bool RegistriesFrozen() noexcept { return g_registries_frozen.load(std::memory_order_acquire); }

/* Process-wide id registries. They live once in the ecs library, so the executable and every
   library that links it see one dense id per type. Key to id only: nothing here points into
   module code, so unloading a game library leaves no dangling state. */
namespace {

template <typename Key> struct IdRegistry {
  std::mutex mutex;
  std::unordered_map<Key, u32> key_to_id;
  u32 next_id = 0;

  u32 GetOrRegister(Key key, const char *frozen_msg) noexcept {
    std::scoped_lock lock(mutex);
    if (auto it = key_to_id.find(key); it != key_to_id.end())
      return it->second;
    if (frozen_msg) {
      MOSAIC_CHECK(!RegistriesFrozen(), frozen_msg);
    }
    const u32 id = next_id++;
    key_to_id.emplace(key, id);
    return id;
  }
};

IdRegistry<ComponentKey> &ComponentReg() {
  static IdRegistry<ComponentKey> r;
  return r;
}

IdRegistry<ResourceKey> &ResourceReg() {
  static IdRegistry<ResourceKey> r;
  return r;
}

IdRegistry<RelationKey> &RelationReg() {
  static IdRegistry<RelationKey> r;
  return r;
}

IdRegistry<u64> &EventChannelReg() {
  static IdRegistry<u64> r;
  return r;
}

} /* namespace */

u32 RegisterComponentId(ComponentKey key) noexcept {
  return ComponentReg().GetOrRegister(
      key, "ecs::RegisterComponentId: component ID creation after the registries "
           "froze - "
           "all component types must register in the registration phase or a reload "
           "quiescence window");
}

void BindComponentKey(ComponentKey stable_key, u32 id) noexcept {
  auto &r = ComponentReg();
  std::scoped_lock lock(r.mutex);
  /* A reloaded module binds its stable keys again. The id is a new one for a type in an anonymous
     namespace, and the same one otherwise. */
  r.key_to_id.insert_or_assign(stable_key, id);
}

u32 ComponentIdForKey(ComponentKey stable_key) noexcept {
  auto &r = ComponentReg();
  std::scoped_lock lock(r.mutex);
  const auto it = r.key_to_id.find(stable_key);
  return it == r.key_to_id.end() ? kInvalidComponentId : it->second;
}

/* Separate resource-id registry: component and resource id spaces never
   cross-match in scheduler dependency analysis. */
u32 RegisterResourceId(ResourceKey key) noexcept {
  return ResourceReg().GetOrRegister(
      key, "ecs::RegisterResourceId: resource ID creation after the registries "
           "froze - "
           "all resource types must register in the registration phase or a reload "
           "quiescence window");
}

RelationId RegisterRelationId(RelationKey key) noexcept {
  return RelationReg().GetOrRegister(
      key, "ecs::RegisterRelationId: relation ID creation after the registries "
           "froze - "
           "all relation types must register in the registration phase or a reload "
           "quiescence window");
}

u32 RegisterEventChannelId(u64 name_hash) noexcept {
  return EventChannelReg().GetOrRegister(
      name_hash, "ecs::RegisterEventChannelId: event channel ID creation after the registries "
                 "froze - all event types must register in the registration phase or a reload "
                 "quiescence window");
}

} /* namespace mosaic::ecs */

namespace mosaic::assets {

AssetGuid AssetGuid::Generate() {
  static std::mutex mtx;
  static std::mt19937_64 rng([] {
    std::random_device rd;
    std::seed_seq seed{rd(), rd(), rd(), rd()};
    return std::mt19937_64(seed);
  }());
  std::scoped_lock lock(mtx);
  AssetGuid g{};
  do {
    g.hi = rng();
    g.lo = rng();
  } while (!g.IsValid());
  return g;
}

} /* namespace mosaic::assets */
