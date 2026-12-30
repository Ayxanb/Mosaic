#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <memory>
#include <span>
#include <mosaic/base/error.hpp>
#include <mosaic/base/type_id.hpp>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/vec3.hpp>

#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/component_storage.hpp>
#include <mosaic/ecs/component_traits.hpp>
#include <mosaic/ecs/detail/archetype_storage.hpp>
#include <mosaic/ecs/detail/entity_pool.hpp>
#include <mosaic/ecs/detail/relation_storage.hpp>
#include <mosaic/ecs/hierarchy_cache.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/query.hpp>
#include <mosaic/ecs/relations.hpp>

namespace mosaic::ecs {

namespace detail {
/// Out of line so that every library draws from one counter.
MOSAIC_ECS_API u64 NextWorldInstanceId() noexcept;

template <typename... Ts> struct AreTypesUnique : std::true_type {};

template <typename Head, typename... Tail>
struct AreTypesUnique<Head, Tail...>
    : std::bool_constant<(!std::is_same_v<Head, Tail> && ...) && AreTypesUnique<Tail...>::value> {};

struct WorldAccess;

/// A component type a world holds storage or type info for, with an address inside the code image
/// whose functions manage it.
struct StorageOwner {
  ComponentId id = kInvalidComponentId;
  const void *code = nullptr;
  u64 count = 0u;
};
} // namespace detail

/// Component types are unqualified, movable object types.
template <typename T>
concept ComponentType = !std::is_reference_v<T> && !std::is_const_v<T> && !std::is_volatile_v<T> &&
                        std::is_destructible_v<T> && std::is_move_constructible_v<T>;

/// Entities with their components, relations, change ticks and lifecycle hooks. Component ids are
/// process-wide; storage is per world.
///
/// Not thread-safe. Any add, remove, create or destroy may move components, so do not keep
/// component pointers or references across one. Structural changes during query iteration are
/// fatal; record them in a CommandBuffer.
class World {
public:
  /// Lifecycle hook; receives the user_data given at registration.
  using EntityHookFn = void (*)(World &, Entity, void *);
  using StructuralMutationViolationFn = void (*)(const char *operation, void *user_data);

  struct HookEntry {
    EntityHookFn fn = nullptr;
    void *user_data = nullptr;
  };

  World() : instance_id_(detail::NextWorldInstanceId()) {}
  World(const World &) = delete;
  World &operator=(const World &) = delete;
  /// Moving invalidates queries made from the source.
  World(World &&) noexcept = default;
  World &operator=(World &&) noexcept = default;

  /// Process-unique id of this world's contents; Clear() assigns a new one.
  [[nodiscard]] u64 InstanceId() const noexcept { return instance_id_; }

  /// Where the (0, 0, 0) of this world's positions lies, in absolute metres. world::ShiftOrigin()
  /// moves it together with what the world holds. Whoever remembers positions between frames
  /// compares it with the value seen last.
  [[nodiscard]] const glm::dvec3 &Origin() const noexcept { return origin_; }
  /// Moves nothing, so meant for a world that is still empty.
  void SetOrigin(const glm::dvec3 &origin) noexcept { origin_ = origin; }

  /// Change tick stamped on additions and mutable accesses; never 0. Starts at 1.
  [[nodiscard]] u32 CurrentTick() const noexcept {
    return std::atomic_ref(world_tick_).load(std::memory_order_relaxed);
  }
  /// Starts and returns the next change tick; safe from any thread. EcsRuntime advances once per
  /// simulation step and SystemScheduler after each system, so that later writes are newer than
  /// that system's run.
  u32 AdvanceTick() noexcept {
    u32 tick = CurrentTick();
    while (!std::atomic_ref(world_tick_)
                .compare_exchange_weak(tick, NextChangeTick(tick), std::memory_order_relaxed)) {
    }
    return NextChangeTick(tick);
  }

  /// Clamps stored ticks older than kMaxChangeAge, so that they never wrap round to look new; does
  /// work once per kMaxChangeAge / 2 ticks. Call only while nothing else uses the world, at least
  /// that often. SystemScheduler::Run() does; a since_tick you keep yourself is not clamped.
  void MaintainChangeTicks() noexcept {
    const u32 now = CurrentTick();
    if (now - swept_tick_ < kMaxChangeAge / 2u)
      return;
    swept_tick_ = now;
    archetypes_.ClampChangeTicks(now);
    sparse_.ClampChangeTicks(now);
  }

  /// True while any query of this world is being iterated.
  [[nodiscard]] bool IsIteratingQueries() const noexcept { return active_queries_.Load() > 0u; }
  [[nodiscard]] u32 ActiveQueryCount() const noexcept { return active_queries_.Load(); }

  /// Replaces the fatal check on structural changes during iteration with `fn`, after which the
  /// change proceeds. Meant for tests; nullptr restores the check.
  void SetStructuralMutationViolationHandler(StructuralMutationViolationFn fn,
                                             void *user_data = nullptr) noexcept {
    violation_handler_ = fn;
    violation_user_data_ = user_data;
  }

  /// Chains component additions on a new entity; each With() or Emplace() is a separate Add().
  class EntityBuilder {
  public:
    EntityBuilder(World &world, Entity entity) noexcept : world_(&world), entity_(entity) {}

    template <typename T>
      requires ComponentType<std::remove_cvref_t<T>>
    EntityBuilder &With(T &&component) {
      using Raw = std::remove_cvref_t<T>;
      world_->Add<Raw>(entity_, std::forward<T>(component));
      return *this;
    }

    template <ComponentType T, typename... Args> EntityBuilder &Emplace(Args &&...args) {
      world_->Add<T>(entity_, std::forward<Args>(args)...);
      return *this;
    }

    [[nodiscard]] Entity Id() const noexcept { return entity_; }
    [[nodiscard]] operator Entity() const noexcept { return entity_; }

  private:
    World *world_;
    Entity entity_;
  };

  /// Creates an entity with no components.
  [[nodiscard]] Entity Create() {
    AssertNoActiveQueries("World::Create");
    const Entity e = entities_.Create();
    archetypes_.AttachEntity(e);
    return e;
  }

  [[nodiscard]] EntityBuilder Spawn() { return EntityBuilder(*this, Create()); }

  struct DefaultComponent;

  /// Creates an entity with all its components at once: archetype components are placed directly in
  /// the target archetype, without intermediate migrations.
  template <typename... Components>
    requires(sizeof...(Components) > 0u &&
             (ComponentType<std::remove_cvref_t<Components>> && ...) &&
             !(sizeof...(Components) == 1u &&
               (std::convertible_to<Components, std::span<const DefaultComponent>> && ...)))
  [[nodiscard]] Entity CreateWith(Components &&...values) {
    static_assert(sizeof...(Components) > 0u, "CreateWith requires at least one component");
    static_assert(detail::AreTypesUnique<std::remove_cvref_t<Components>...>::value,
                  "CreateWith requires unique component types");
    const Entity e = Create();
    AttachBatchImpl(e, std::forward<Components>(values)...);
    return e;
  }

  struct DefaultComponent {
    ComponentId id = kInvalidComponentId;
    size_t size = 0u;
    size_t align = 1u;
    detail::ComponentTypeInfo archetype{};
    void (*construct_default)(void *dst) = nullptr;
    void (*destroy)(void *dst) noexcept = nullptr;
    void (*add_sparse)(World &, Entity) = nullptr;
    void (*rebind_sparse)(World &) = nullptr;
  };

  template <typename T> [[nodiscard]] static DefaultComponent DescribeDefaultComponent() {
    DefaultComponent result{};
    result.id = ComponentIdFor<T>();
    result.size = sizeof(T);
    result.align = alignof(T);
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      result.archetype = detail::MakeComponentTypeInfo<T>(result.id);
      result.construct_default = [](void *dst) { ::new (dst) T(); };
      result.destroy = [](void *dst) noexcept { std::destroy_at(static_cast<T *>(dst)); };
    } else {
      result.rebind_sparse = [](World &world) {
        const ComponentId id = ComponentIdFor<T>();
        if (auto *set = world.sparse_.TryGet<T>(id))
          world.sparse_.Replace(id, std::make_unique<SparseSet<T>>(std::move(*set)));
      };
      result.add_sparse = [](World &world, Entity entity) {
        if (world.IsValid(entity) &&
            !world.Has<T>(entity)) // an added hook may have attached or destroyed it
          world.AddSparseDiscard<T>(entity);
      };
    }
    return result;
  }

  /// Type-erased CreateWith() with default-constructed components. `components` must be sorted by
  /// id and unique.
  [[nodiscard]] Entity CreateWith(std::span<const DefaultComponent> components) {
    constexpr size_t kInlineIds = 16u;
    std::array<ComponentId, kInlineIds> inline_ids{};
    std::vector<ComponentId> heap_ids;
    size_t arch_count = 0u;

    for (size_t i = 0; i < components.size(); ++i) {
      const auto &component = components[i];
      MOSAIC_CHECK(i == 0 || components[i - 1].id < component.id,
                   "Batch component ids must be unique and sorted");
      if (component.construct_default) {
        archetypes_.RegisterTypeInfo(component.archetype);
        if (arch_count < kInlineIds) {
          inline_ids[arch_count] = component.id;
        } else {
          if (heap_ids.empty()) {
            heap_ids.reserve(components.size());
            heap_ids.insert(heap_ids.end(), inline_ids.begin(), inline_ids.end());
          }
          heap_ids.push_back(component.id);
        }
        ++arch_count;
      }
    }

    const std::span<const ComponentId> ids =
        heap_ids.empty() ? std::span<const ComponentId>(inline_ids.data(), arch_count)
                         : std::span<const ComponentId>(heap_ids.data(), heap_ids.size());

    const Entity entity = Create();
    const u64 start_instance_id = instance_id_;
    if (!ids.empty()) {
      const auto row = archetypes_.AllocateBatchRow(entity, ids, CurrentTick());
      auto &archetype = archetypes_.ArchetypeAt(row.archetype_id);
      u32 constructed = 0u;
      for (const auto &component : components) {
        if (!component.construct_default)
          continue;
        auto &column = archetype.columns[constructed];
        MOSAIC_ASSERT(column.TypeInfo().id == component.id,
                      "Archetype column order must match sorted component ids");
        component.construct_default(column.ElementPtr(row.row));
        ++constructed;
      }
    }
    for (const auto &component : components) {
      if (instance_id_ != start_instance_id || !IsValid(entity))
        break;
      if (component.add_sparse)
        component.add_sparse(*this, entity);
    }
    if (!on_component_added_hooks_.empty()) {
      for (const ComponentId cid : ids) {
        if (instance_id_ != start_instance_id || !IsValid(entity))
          break;
        if (HasById(entity, cid))
          InvokeComponentHooks(on_component_added_hooks_, cid, entity, true);
      }
    }
    return entity;
  }

  /// Called by Destroy() before the entity's components are removed. Registering the same function
  /// and user_data twice has no effect. Clear() drops all hooks.
  void RegisterOnDestroy(EntityHookFn fn, void *user_data = nullptr) {
    if (!fn)
      return;
    for (const HookEntry &entry : on_destroy_hooks_) {
      if (entry.fn == fn && entry.user_data == user_data)
        return;
    }
    on_destroy_hooks_.push_back(HookEntry{fn, user_data});
  }

  /// Called after T is attached, including by creation; not when Set() replaces a value.
  template <typename T> void RegisterOnComponentAdded(EntityHookFn fn, void *user_data = nullptr) {
    RegisterOnComponentAddedById(ComponentIdFor<T>(), fn, user_data);
  }

  void RegisterOnComponentAddedById(ComponentId id, EntityHookFn fn, void *user_data = nullptr) {
    if (!fn)
      return;
    auto &list = on_component_added_hooks_[id];
    for (const HookEntry &entry : list) {
      if (entry.fn == fn && entry.user_data == user_data)
        return;
    }
    list.push_back(HookEntry{fn, user_data});
  }

  /// Called before T is detached, by Remove() or Destroy(); not by Clear() or ResetComponent().
  template <typename T>
  void RegisterOnComponentRemoved(EntityHookFn fn, void *user_data = nullptr) {
    RegisterOnComponentRemovedById(ComponentIdFor<T>(), fn, user_data);
  }

  void RegisterOnComponentRemovedById(ComponentId id, EntityHookFn fn, void *user_data = nullptr) {
    if (!fn)
      return;
    auto &list = on_component_removed_hooks_[id];
    for (const HookEntry &entry : list) {
      if (entry.fn == fn && entry.user_data == user_data)
        return;
    }
    list.push_back(HookEntry{fn, user_data});
  }

  [[deprecated("engine internal, without a replacement")]] void
  NotifyComponentAddedById(ComponentId id, Entity entity);

  /// Removes the entity with its components and relations. Invalid or already-destroyed handles are
  /// ignored, as are recursive calls from its own hooks.
  void Destroy(Entity entity) {
    AssertNoActiveQueries("World::Destroy");
    if (!entities_.IsValid(entity))
      return;
    if (!on_destroy_hooks_.empty() || !on_component_removed_hooks_.empty()) {
      if (std::find(destroying_entities_.begin(), destroying_entities_.end(), entity) !=
          destroying_entities_.end())
        return;
      struct DestroyingGuard {
        std::vector<Entity> &list;
        Entity target;
        ~DestroyingGuard() {
          const auto it = std::find(list.begin(), list.end(), target);
          if (it != list.end())
            list.erase(it);
        }
      };
      destroying_entities_.push_back(entity);
      const DestroyingGuard guard{destroying_entities_, entity};
      const u64 start_instance_id = instance_id_;

      if (!on_destroy_hooks_.empty()) {
        constexpr size_t kInlineHooks = 16u;
        std::array<HookEntry, kInlineHooks> inline_hooks{};
        std::vector<HookEntry> heap_hooks;
        std::span<const HookEntry> hooks;
        const size_t hook_count = on_destroy_hooks_.size();
        if (hook_count <= kInlineHooks) {
          std::copy_n(on_destroy_hooks_.data(), hook_count, inline_hooks.data());
          hooks = std::span<const HookEntry>(inline_hooks.data(), hook_count);
        } else {
          heap_hooks = on_destroy_hooks_;
          hooks = heap_hooks;
        }
        for (const HookEntry &hook : hooks) {
          if (instance_id_ != start_instance_id || !entities_.IsValid(entity))
            return;
          hook.fn(*this, entity, hook.user_data);
        }
        if (instance_id_ != start_instance_id || !entities_.IsValid(entity))
          return;
      }

      if (!on_component_removed_hooks_.empty()) {
        constexpr size_t kInlineIds = 16u;
        std::array<ComponentId, kInlineIds> inline_ids{};
        std::vector<ComponentId> heap_ids;
        size_t id_count = 0u;
        const auto push_id = [&](ComponentId cid) {
          if (heap_ids.empty() && id_count < kInlineIds) {
            inline_ids[id_count++] = cid;
          } else {
            if (heap_ids.empty()) {
              heap_ids.reserve(kInlineIds * 2u);
              heap_ids.insert(heap_ids.end(), inline_ids.begin(), inline_ids.begin() + id_count);
            }
            heap_ids.push_back(cid);
            ++id_count;
          }
        };

        // Collect archetype-stored components on `entity` with removal hooks.
        const detail::EntityRecord rec = archetypes_.RecordOf(entity.index);
        if (rec.row != U32_MAX) {
          const auto &arch = archetypes_.ArchetypeAt(rec.archetype_id);
          for (const ComponentId cid : arch.types) {
            const auto it = on_component_removed_hooks_.find(cid);
            if (it != on_component_removed_hooks_.end() && !it->second.empty())
              push_id(cid);
          }
        }

        // Collect sparse-set-stored components on `entity` with removal hooks.
        for (const auto &[cid, hooks] : on_component_removed_hooks_) {
          if (hooks.empty())
            continue;
          const BaseSparseSet *set = sparse_.Base(cid);
          if (set != nullptr && set->Has(entity.index))
            push_id(cid);
        }

        const std::span<ComponentId> ids =
            heap_ids.empty() ? std::span<ComponentId>(inline_ids.data(), id_count)
                             : std::span<ComponentId>(heap_ids.data(), heap_ids.size());
        std::sort(ids.begin(), ids.end());

        for (const ComponentId cid : ids) {
          if (instance_id_ != start_instance_id || !entities_.IsValid(entity))
            return;
          if (!HasById(entity, cid))
            continue;
          InvokeComponentHooks(on_component_removed_hooks_, cid, entity);
        }
        if (instance_id_ != start_instance_id || !entities_.IsValid(entity))
          return;
      }
    }
    archetypes_.RemoveEntity(entity);
    sparse_.RemoveEntity(entity);
    relations_.RemoveEntity(entity);
    entities_.Destroy(entity);
  }

  [[nodiscard]] bool IsValid(Entity entity) const noexcept { return entities_.IsValid(entity); }
  [[nodiscard]] u64 EntityCount() const noexcept { return entities_.Count(); }
  /// The live entity in slot `index`, or InvalidEntity.
  [[nodiscard]] Entity EntityAt(u32 index) const noexcept { return entities_.At(index); }
  /// Live entities in unspecified order; invalidated by creation and destruction.
  [[nodiscard]] std::span<const Entity> Entities() const noexcept { return entities_.Entities(); }
  /// Preallocates entity bookkeeping.
  void ReserveEntities(u64 count) { entities_.Reserve(count); }

  /// Removes every entity, component, relation and lifecycle hook. Component ids and the origin
  /// remain, and the change tick keeps counting so that systems' last_run_tick stays valid.
  void Clear() {
    AssertNoActiveQueries("World::Clear");
    archetypes_.Clear();
    sparse_.Clear();
    relations_.Clear();
    entities_.Clear();
    hierarchy_ = {};
    on_destroy_hooks_.clear();
    on_component_added_hooks_.clear();
    on_component_removed_hooks_.clear();
    destroying_entities_.clear();
    instance_id_ = detail::NextWorldInstanceId();
  }

  /// Moves every entity of `source` here, with its components and relations, and clears `source` as
  /// Clear() does. Its cost is that of copying the memory, so a world that another thread has
  /// filled can join a running one within a frame. Returns the new entity for each entity index in
  /// `source`, InvalidEntity where none was alive.
  ///
  /// Entity handles inside components, such as the links of HierarchyComponent, still name the old
  /// entities. `relink`, called with what this function returns once all components have arrived,
  /// is the place to replace them. The components count as added now, and the added hooks of this
  /// world run after `relink`. Positions are not converted between different origins.
  template <typename Fn> std::vector<Entity> MoveEntitiesFrom(World &source, Fn &&relink) {
    AssertNoActiveQueries("World::MoveEntitiesFrom");
    source.AssertNoActiveQueries("World::MoveEntitiesFrom");
    MOSAIC_CHECK(this != &source, "ecs::World::MoveEntitiesFrom requires another world");
    std::vector<Entity> moved;
    for (const Entity old : source.Entities()) {
      if (old.index >= moved.size())
        moved.resize(static_cast<size_t>(old.index) + 1u, InvalidEntity);
      moved[old.index] = old;
    }
    /* In index order, so that the order of the new entities does not depend on what the source
       destroyed before. */
    for (Entity &entity : moved)
      if (entity.IsValid())
        entity = entities_.Create();
    archetypes_.MoveAllFrom(source.archetypes_, moved, CurrentTick());
    sparse_.MoveAllFrom(source.sparse_, moved, CurrentTick());
    relations_.AddAllFrom(source.relations_, moved);
    source.Clear();
    relink(std::span<const Entity>(moved));
    RunAddedHooks(moved);
    return moved;
  }
  std::vector<Entity> MoveEntitiesFrom(World &source) {
    return MoveEntitiesFrom(source, [](std::span<const Entity>) {});
  }

  /// Attaches T, constructed from `args`. A dead entity or an already attached T is fatal, as is a
  /// hook that removes it again.
  template <ComponentType T, typename... Args> T &Add(Entity entity, Args &&...args) {
    AssertNoActiveQueries("World::Add");
    MOSAIC_CHECK(IsValid(entity), "ecs::World::Add requires a live entity");
    T *result = nullptr;
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      result = &archetypes_.Add<T>(entity, CurrentTick(), std::forward<Args>(args)...);
    } else {
      result = &sparse_.GetOrCreate<T>(ComponentIdFor<T>())
                    .AddWithTick(entity, CurrentTick(), std::forward<Args>(args)...);
    }
    if (!on_component_added_hooks_.empty()) {
      if (InvokeComponentHooks(on_component_added_hooks_, ComponentIdFor<T>(), entity)) {
        T *refreshed = TryGet<T>(entity);
        MOSAIC_CHECK(refreshed != nullptr, "ecs::World::Add: on_component_added hook destroyed the "
                                           "entity or removed the added component");
        return *refreshed;
      }
    }
    return *result;
  }

  /// The same for a braced value, as in Add<LightComponent>(entity, {.intensity = 3.0f}).
  template <ComponentType T> T &Add(Entity entity, T &&value) {
    return Add<T, T>(entity, std::move(value));
  }

  /// Replaces the value of T, marking it changed, or adds it. A dead entity is fatal.
  template <ComponentType T, typename... Args> T &Set(Entity entity, Args &&...args) {
    MOSAIC_CHECK(IsValid(entity), "ecs::World::Set requires a live entity");
    if (T *existing = TryGet<T>(entity)) {
      if constexpr (sizeof...(Args) == 1u && (std::is_assignable_v<T &, Args> && ...)) {
        ((*existing = std::forward<Args>(args)), ...);
      } else if constexpr (std::is_move_assignable_v<T>) {
        *existing = T(std::forward<Args>(args)...);
      } else {
        std::destroy_at(existing);
        ::new (existing) T(std::forward<Args>(args)...);
      }
      return *existing;
    }
    return Add<T, Args...>(entity, std::forward<Args>(args)...);
  }
  template <ComponentType T> T &Set(Entity entity, T &&value) {
    return Set<T, T>(entity, std::move(value));
  }

  template <typename T>
    requires(ComponentStorageMode<T>() == StorageMode::Sparse)
  [[deprecated("internal; use View, TryGet and Add")]] SparseSet<T> &SparseStorage();

  /// Number of live instances of T.
  template <typename T> [[nodiscard]] u64 ComponentCount() const noexcept {
    const ComponentId id = ComponentIdFor<T>();
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      return archetypes_.ComponentCount(id);
    } else {
      const auto *set = sparse_.TryGet<T>(id);
      return set ? set->size() : 0u;
    }
  }

  [[nodiscard]] u32 ArchetypeCount() const noexcept { return archetypes_.ActiveArchetypeCount(); }

  [[nodiscard]] bool HasById(Entity entity, ComponentId id) const noexcept {
    if (!IsValid(entity))
      return false;
    if (archetypes_.Has(entity, id))
      return true;
    const BaseSparseSet *set = sparse_.Base(id);
    return set != nullptr && set->Has(entity.index);
  }

  /// Detaches the component after running its removal hooks; a no-op when absent or the entity is
  /// dead.
  void RemoveById(Entity entity, ComponentId id) noexcept {
    AssertNoActiveQueries("World::Remove");
    if (!HasById(entity, id))
      return;
    if (!on_component_removed_hooks_.empty()) {
      const u64 start_instance_id = instance_id_;
      InvokeComponentHooks(on_component_removed_hooks_, id, entity);
      // A hook may destroy the entity, reset the storage or clear the world.
      if (instance_id_ != start_instance_id || !HasById(entity, id))
        return;
    }
    if (archetypes_.Has(entity, id))
      archetypes_.RemoveById(entity, id);
    else
      sparse_.Base(id)->Remove(entity.index);
  }

  /// Destroys every instance of `id` and the per-world type info without running hooks, so no code
  /// of an unloading module stays referenced.
  void ResetComponent(ComponentId id) {
    AssertNoActiveQueries("World::ResetComponent");
    archetypes_.ResetComponent(id);
    sparse_.Reset(id);
  }

  using StorageOwner [[deprecated("engine internal, without a replacement")]] =
      detail::StorageOwner;
  [[deprecated(
      "engine internal, without a replacement")]] [[nodiscard]] std::vector<detail::StorageOwner>
  StorageOwners() const;

  [[deprecated("engine internal, without a replacement")]] void
  RebindComponent(const DefaultComponent &component);

  /// Registers the lifecycle hooks of `other` here too, with their user_data. They are not called
  /// for what this world already holds.
  void CopyHooks(const World &other) {
    for (const HookEntry &hook : other.on_destroy_hooks_)
      RegisterOnDestroy(hook.fn, hook.user_data);
    for (const auto &[id, hooks] : other.on_component_added_hooks_)
      for (const HookEntry &hook : hooks)
        RegisterOnComponentAddedById(id, hook.fn, hook.user_data);
    for (const auto &[id, hooks] : other.on_component_removed_hooks_)
      for (const HookEntry &hook : hooks)
        RegisterOnComponentRemovedById(id, hook.fn, hook.user_data);
  }

  [[deprecated("engine internal, without a replacement")]] void
  RemoveHooksIf(bool (*matches)(const void *code, void *context), void *context);
  [[deprecated("engine internal, without a replacement")]] [[nodiscard]] detail::ArchetypeStorage &
  ArchetypeStorageMutable() noexcept;

  /// Component of a live entity, or null. The non-const form marks T changed; use TryGetConst() to
  /// read.
  template <typename T> T *TryGet(Entity entity) noexcept {
    if (!IsValid(entity))
      return nullptr;
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      return archetypes_.TryGetMutable<T>(entity, CurrentTick());
    } else {
      auto *set = sparse_.TryGet<T>(ComponentIdFor<T>());
      return set ? set->GetMutableWithTick(entity.index, CurrentTick()) : nullptr;
    }
  }

  template <typename T> const T *TryGet(Entity entity) const noexcept {
    if (!IsValid(entity))
      return nullptr;
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      return archetypes_.TryGetConst<T>(entity);
    } else {
      const auto *set = sparse_.TryGet<T>(ComponentIdFor<T>());
      return set ? set->Get(entity.index) : nullptr;
    }
  }

  template <typename T> [[nodiscard]] const T *TryGetConst(Entity entity) const noexcept {
    return TryGet<T>(entity);
  }

  /// Mutable access that leaves change ticks alone, for parallel systems that call MarkChanged()
  /// afterwards.
  template <typename T> [[nodiscard]] T *TryGetUnmarked(Entity entity) noexcept {
    if (!IsValid(entity))
      return nullptr;
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      return archetypes_.TryGetUnmarked<T>(entity);
    } else {
      auto *set = sparse_.TryGet<T>(ComponentIdFor<T>());
      return set ? set->Get(entity.index) : nullptr;
    }
  }

  template <typename T> [[nodiscard]] const T &GetConst(Entity entity) const {
    return Get<T>(entity);
  }

  /// Like TryGet(), but a missing component is fatal. Use GetConst() to read without marking T
  /// changed.
  template <typename T> T &Get(Entity entity) {
    T *component = TryGet<T>(entity);
    MOSAIC_CHECK(component != nullptr, "ecs::World::Get requires an attached component");
    return *component;
  }

  template <typename T> const T &Get(Entity entity) const {
    const T *component = TryGet<T>(entity);
    MOSAIC_CHECK(component != nullptr, "ecs::World::Get requires an attached component");
    return *component;
  }

  template <typename T> bool Has(Entity entity) const noexcept {
    if (!IsValid(entity))
      return false;
    const ComponentId id = ComponentIdFor<T>();
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      return archetypes_.Has(entity, id);
    } else {
      const auto *set = sparse_.TryGet<T>(id);
      return set != nullptr && set->Has(entity.index);
    }
  }

  template <typename T> void Remove(Entity entity) noexcept {
    RemoveById(entity, ComponentIdFor<T>());
  }

  /// Stamps T with the current tick; a no-op when absent.
  template <typename T> void MarkChanged(Entity entity) noexcept {
    if (!IsValid(entity))
      return;
    const ComponentId id = ComponentIdFor<T>();
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      archetypes_.MarkChanged(entity, id, CurrentTick());
    } else if (auto *set = sparse_.TryGet<T>(id)) {
      set->MarkChangedForEntity(entity.index, CurrentTick());
    }
  }

  /// True when T is attached and was added after `since_tick`.
  template <typename T> [[nodiscard]] bool IsAdded(Entity entity, u32 since_tick) const noexcept {
    if (!IsValid(entity))
      return false;
    const ComponentId id = ComponentIdFor<T>();
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      return IsTickNewer(archetypes_.AddedTick(entity, id), since_tick);
    } else {
      const auto *set = sparse_.TryGet<T>(id);
      return set != nullptr && IsTickNewer(set->AddedTickForEntity(entity.index), since_tick);
    }
  }

  /// True when T is attached and was changed after `since_tick`.
  template <typename T> [[nodiscard]] bool IsChanged(Entity entity, u32 since_tick) const noexcept {
    if (!IsValid(entity))
      return false;
    const ComponentId id = ComponentIdFor<T>();
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      return IsTickNewer(archetypes_.ChangedTick(entity, id), since_tick);
    } else {
      const auto *set = sparse_.TryGet<T>(id);
      return set != nullptr && IsTickNewer(set->ChangedTickForEntity(entity.index), since_tick);
    }
  }

  /// Adds a directed relation stored outside the archetypes; adding it twice has no effect. Both
  /// entities must be alive.
  template <typename Rel> void AddRelation(Entity source, Entity target) {
    MOSAIC_CHECK(IsValid(source) && IsValid(target),
                 "ecs::World::AddRelation requires live source and target entities");
    relations_.Add(RelationIdFor<Rel>(), source, target);
  }

  template <typename Rel> void RemoveRelation(Entity source, Entity target) noexcept {
    if (!IsValid(source) || !IsValid(target))
      return;
    relations_.Remove(RelationIdFor<Rel>(), source, target);
  }

  /// Type-erased AddRelation() that ignores dead entities.
  void AddRelationById(RelationId rel, Entity source, Entity target) {
    if (!IsValid(source) || !IsValid(target))
      return;
    relations_.Add(rel, source, target);
  }

  void RemoveRelationById(RelationId rel, Entity source, Entity target) noexcept {
    if (!IsValid(source) || !IsValid(target))
      return;
    relations_.Remove(rel, source, target);
  }

  /// Targets of `source`, in unspecified order; invalidated by relation changes and Destroy().
  [[nodiscard]] std::span<const Entity> TargetsById(RelationId rel, Entity source) const noexcept {
    return IsValid(source) ? relations_.Targets(rel, source) : std::span<const Entity>{};
  }

  template <typename Rel>
  [[nodiscard]] bool HasRelation(Entity source, Entity target) const noexcept {
    if (!IsValid(source) || !IsValid(target))
      return false;
    return relations_.Has(RelationIdFor<Rel>(), source, target);
  }

  template <typename Rel>
  [[nodiscard]] std::span<const Entity> Targets(Entity source) const noexcept {
    if (!IsValid(source))
      return {};
    return relations_.Targets(RelationIdFor<Rel>(), source);
  }

  /// Sources pointing at `target`; same lifetime as Targets().
  template <typename Rel>
  [[nodiscard]] std::span<const Entity> Sources(Entity target) const noexcept {
    if (!IsValid(target))
      return {};
    return relations_.Sources(RelationIdFor<Rel>(), target);
  }

  /// A query over the current archetypes; see Query for the terms. `since_tick` bounds the Added
  /// and Changed filters. Use it before the next structural change.
  template <typename... Terms> [[nodiscard]] Query<Terms...> View(u32 since_tick = 0u) {
    return Query<Terms...>(&archetypes_, &sparse_, CurrentTick(), since_tick,
                           &active_queries_.count);
  }

  template <typename... Terms>
    requires Query<Terms...>::Spec::kIsReadOnly
  [[nodiscard]] Query<Terms...> View(u32 since_tick = 0u) const {
    return Query<Terms...>(&archetypes_, &sparse_, CurrentTick(), since_tick,
                           &active_queries_.count);
  }

  /// Derived transform-hierarchy cache maintained by world/world_hierarchy.hpp.
  [[nodiscard]] HierarchyCache &Hierarchy() noexcept { return hierarchy_; }
  [[nodiscard]] const HierarchyCache &Hierarchy() const noexcept { return hierarchy_; }

  /// Copies entities, components, relations, tick and origin; hooks are left to CopyHooks. Fails
  /// when a component type cannot be copied.
  [[nodiscard]] Result<World> CloneEntityState() const {
    Result<detail::ArchetypeStorage> cloned_archetypes = archetypes_.Clone();
    if (!cloned_archetypes)
      return std::unexpected(std::move(cloned_archetypes.error()));
    Result<ComponentStorage> cloned_sparse = sparse_.Clone();
    if (!cloned_sparse)
      return std::unexpected(std::move(cloned_sparse.error()));
    World copy;
    copy.entities_ = entities_;
    copy.archetypes_ = std::move(*cloned_archetypes);
    copy.sparse_ = std::move(*cloned_sparse);
    copy.relations_ = relations_.Clone();
    copy.world_tick_ = CurrentTick();
    copy.swept_tick_ = swept_tick_;
    copy.origin_ = origin_;
    return copy;
  }

private:
  friend struct WorldTickAccess; // tests start the tick near a wrap
  friend struct detail::WorldAccess;

  void AssertNoActiveQueries(const char *operation) const noexcept {
    if (!IsIteratingQueries()) [[likely]]
      return;
    if (violation_handler_) {
      violation_handler_(operation, violation_user_data_);
      return;
    }
    (void)operation;
    MOSAIC_CHECK(false,
                 "Structural ECS mutation during active Query iteration; defer via CommandBuffer");
  }

  bool InvokeComponentHooks(const std::unordered_map<ComponentId, std::vector<HookEntry>> &table,
                            ComponentId id, Entity entity, bool require_present = false) {
    const auto it = table.find(id);
    if (it == table.end() || it->second.empty())
      return false;
    const u64 start_instance_id = instance_id_;
    constexpr size_t kInlineHooks = 16u;
    std::array<HookEntry, kInlineHooks> inline_hooks{};
    std::vector<HookEntry> heap_hooks;
    std::span<const HookEntry> hooks;
    const size_t hook_count = it->second.size();
    if (hook_count <= kInlineHooks) {
      std::copy_n(it->second.data(), hook_count, inline_hooks.data());
      hooks = std::span<const HookEntry>(inline_hooks.data(), hook_count);
    } else {
      heap_hooks = it->second;
      hooks = heap_hooks;
    }
    for (const HookEntry &hook : hooks) {
      if (instance_id_ != start_instance_id || !entities_.IsValid(entity))
        break;
      if (require_present && !HasById(entity, id))
        break;
      hook.fn(*this, entity, hook.user_data);
    }
    return true;
  }

  void RunAddedHooks(std::span<const Entity> entities) {
    std::vector<ComponentId> ids;
    for (const auto &[id, hooks] : on_component_added_hooks_)
      if (!hooks.empty())
        ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    const u64 start_instance_id = instance_id_;
    for (const ComponentId id : ids) {
      for (const Entity entity : entities) {
        if (instance_id_ != start_instance_id)
          return;
        if (HasById(entity, id))
          InvokeComponentHooks(on_component_added_hooks_, id, entity, true);
      }
    }
  }

  template <ComponentType T, typename... Args>
  void AddSparseDiscard(Entity entity, Args &&...args) {
    AssertNoActiveQueries("World::Add");
    MOSAIC_CHECK(IsValid(entity), "ecs::World::Add requires a live entity");
    sparse_.GetOrCreate<T>(ComponentIdFor<T>())
        .AddWithTick(entity, CurrentTick(), std::forward<Args>(args)...);
    if (!on_component_added_hooks_.empty())
      InvokeComponentHooks(on_component_added_hooks_, ComponentIdFor<T>(), entity, true);
  }

  template <typename T> void AttachBatchSparse(Entity e, T &&value) {
    using Raw = std::remove_cvref_t<T>;
    if constexpr (ComponentStorageMode<Raw>() == StorageMode::Sparse) {
      // Added hooks have run by now: one may have attached Raw or destroyed `e`.
      if (!IsValid(e))
        return;
      if (Raw *existing = TryGet<Raw>(e)) {
        if constexpr (std::is_assignable_v<Raw &, T>) {
          *existing = std::forward<T>(value);
        } else if constexpr (std::is_move_assignable_v<Raw>) {
          *existing = Raw(std::forward<T>(value));
        } else {
          std::destroy_at(existing);
          ::new (existing) Raw(std::forward<T>(value));
        }
        return;
      }
      AddSparseDiscard<Raw>(e, std::forward<T>(value));
    }
  }

  template <typename T> void RegisterBatchArchInfo(std::vector<ComponentId> &ids) {
    using Raw = std::remove_cvref_t<T>;
    if constexpr (ComponentStorageMode<Raw>() == StorageMode::Archetype) {
      const ComponentId id = ComponentIdFor<Raw>();
      archetypes_.EnsureTypeInfo<Raw>(id);
      ids.push_back(id);
    }
  }

  template <typename T>
  void ConstructBatchArchComponent(detail::Archetype &arch, u32 row, T &&value) {
    using Raw = std::remove_cvref_t<T>;
    if constexpr (ComponentStorageMode<Raw>() == StorageMode::Archetype) {
      const u32 col = arch.FindColumn(ComponentIdFor<Raw>());
      ::new (arch.columns[col].ElementPtr(row)) Raw(std::forward<T>(value));
    }
  }

  template <typename... Components> void AttachBatchImpl(Entity e, Components &&...values) {
    static_assert(detail::AreTypesUnique<std::remove_cvref_t<Components>...>::value,
                  "AttachBatchImpl requires unique component types");
    const u64 start_instance_id = instance_id_;
    constexpr size_t kArchCount =
        ((ComponentStorageMode<std::remove_cvref_t<Components>>() == StorageMode::Archetype ? 1u
                                                                                            : 0u) +
         ...);
    if constexpr (kArchCount > 0u) {
      std::vector<ComponentId> ids;
      ids.reserve(kArchCount);
      (RegisterBatchArchInfo<Components>(ids), ...);
      std::sort(ids.begin(), ids.end());
      ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
      const auto alloc = archetypes_.AllocateBatchRow(e, ids, CurrentTick());
      auto &arch = archetypes_.ArchetypeAt(alloc.archetype_id);
      (ConstructBatchArchComponent(arch, alloc.row, std::forward<Components>(values)), ...);
      if (!on_component_added_hooks_.empty()) {
        for (const ComponentId cid : ids) {
          if (instance_id_ != start_instance_id || !IsValid(e))
            break;
          if (HasById(e, cid))
            InvokeComponentHooks(on_component_added_hooks_, cid, e, true);
        }
      }
    }
    if (instance_id_ == start_instance_id && IsValid(e))
      (AttachBatchSparse(e, std::forward<Components>(values)), ...);
  }

  EntityPool entities_;
  detail::ArchetypeStorage archetypes_;
  ComponentStorage sparse_;
  detail::RelationStorage relations_;
  HierarchyCache hierarchy_;
  std::vector<HookEntry> on_destroy_hooks_;
  std::unordered_map<ComponentId, std::vector<HookEntry>> on_component_added_hooks_;
  std::unordered_map<ComponentId, std::vector<HookEntry>> on_component_removed_hooks_;
  std::vector<Entity> destroying_entities_;
  glm::dvec3 origin_{0.0};
  u64 instance_id_ = 0u;
  mutable u32 world_tick_ = 1u;
  u32 swept_tick_ = 1u;
  mutable detail::QueryIterationCounter active_queries_{};
  StructuralMutationViolationFn violation_handler_ = nullptr;
  void *violation_user_data_ = nullptr;
};

namespace detail {

/// The storage and hooks of a World, for CommandBuffer and module hot reload.
struct WorldAccess {
  [[nodiscard]] static ArchetypeStorage &Archetypes(World &world) noexcept {
    return world.archetypes_;
  }

  /// The set holding T, created on demand.
  template <typename T>
    requires(ComponentStorageMode<T>() == StorageMode::Sparse)
  [[nodiscard]] static SparseSet<T> &Sparse(World &world) {
    return world.sparse_.template GetOrCreate<T>(ComponentIdFor<T>());
  }

  static void NotifyAdded(World &world, ComponentId id, Entity entity) {
    if (!world.on_component_added_hooks_.empty())
      world.InvokeComponentHooks(world.on_component_added_hooks_, id, entity);
  }

  [[nodiscard]] static std::vector<StorageOwner> StorageOwners(const World &world) {
    std::vector<StorageOwner> owners;
    world.archetypes_.ForEachTypeInfo([&](ComponentId id, const void *code) {
      owners.push_back({id, code, world.archetypes_.ComponentCount(id)});
    });
    for (ComponentId id = 0u; id < world.sparse_.TypeCount(); ++id)
      if (const BaseSparseSet *set = world.sparse_.Base(id))
        owners.push_back({id, set->CodeAddress(), set->size()});
    return owners;
  }

  /// Moves the storage of `component.id` onto functions instantiated in the caller's code image, so
  /// the previous module can be unloaded while the data stays. `component` must describe the stored
  /// type.
  static void Rebind(World &world, const World::DefaultComponent &component) {
    world.AssertNoActiveQueries("WorldAccess::Rebind");
    if (component.rebind_sparse)
      component.rebind_sparse(world);
    else
      world.archetypes_.Rebind(component.archetype);
  }

  /// Removes every lifecycle hook whose function `matches` selects.
  static void RemoveHooksIf(World &world, bool (*matches)(const void *code, void *context),
                            void *context) {
    const auto pred = [matches, context](const World::HookEntry &hook) {
      return matches(reinterpret_cast<const void *>(hook.fn), context);
    };
    std::erase_if(world.on_destroy_hooks_, pred);
    for (auto *table : {&world.on_component_added_hooks_, &world.on_component_removed_hooks_})
      for (auto &[id, hooks] : *table)
        std::erase_if(hooks, pred);
  }
};

} // namespace detail

inline void World::NotifyComponentAddedById(ComponentId id, Entity entity) {
  detail::WorldAccess::NotifyAdded(*this, id, entity);
}
template <typename T>
  requires(ComponentStorageMode<T>() == StorageMode::Sparse)
SparseSet<T> &World::SparseStorage() {
  return detail::WorldAccess::Sparse<T>(*this);
}
inline std::vector<detail::StorageOwner> World::StorageOwners() const {
  return detail::WorldAccess::StorageOwners(*this);
}
inline void World::RebindComponent(const DefaultComponent &component) {
  detail::WorldAccess::Rebind(*this, component);
}
inline void World::RemoveHooksIf(bool (*matches)(const void *code, void *context), void *context) {
  detail::WorldAccess::RemoveHooksIf(*this, matches, context);
}
inline detail::ArchetypeStorage &World::ArchetypeStorageMutable() noexcept {
  return detail::WorldAccess::Archetypes(*this);
}

} // namespace mosaic::ecs
