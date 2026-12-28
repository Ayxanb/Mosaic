#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/component_traits.hpp>
#include <mosaic/ecs/detail/archetype.hpp>
#include <mosaic/ecs/entity.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/world.hpp>

namespace mosaic::ecs {

/// Placeholder for an entity that CommandBuffer::Flush() will create. Usable only with the buffer
/// that issued it and only until its next Flush() or Clear().
struct DeferredEntity {
  u32 stream_index = U32_MAX;
  u32 local_index = U32_MAX;

  [[nodiscard]] constexpr bool IsValid() const noexcept {
    return stream_index != U32_MAX && local_index != U32_MAX;
  }
  constexpr bool operator==(const DeferredEntity &) const noexcept = default;
};

inline constexpr DeferredEntity InvalidDeferredEntity{};

/// Records structural changes and applies them at a synchronization point.
///
/// Recording is safe from any thread: each job worker appends to its own stream without locking,
/// other threads share one locked stream. Flush(), Clear(), ClearForModule() and moving require
/// that nobody is recording. Payloads are moved into 64-byte aligned arena blocks, so over-aligned
/// components are supported and never relocated before commit.
///
/// Commands of one thread apply in recording order. Across threads they apply by worker index, so
/// the order of conflicting commands recorded by parallel work depends on which workers ran it.
class CommandBuffer {
public:
  CommandBuffer() = default;
  CommandBuffer(const CommandBuffer &) = delete;
  CommandBuffer &operator=(const CommandBuffer &) = delete;

  /// Movable only at quiescence (no concurrent appends).
  CommandBuffer(CommandBuffer &&other) noexcept : streams_(std::move(other.streams_)) {}
  CommandBuffer &operator=(CommandBuffer &&other) noexcept {
    if (this != &other)
      streams_ = std::move(other.streams_);
    return *this;
  }

  /// Creates an entity with default-constructed components, placed directly in its final archetype
  /// at Flush().
  template <typename... Components> void Create() {
    static_assert(detail::AreTypesUnique<std::remove_cvref_t<Components>...>::value);
    static_assert(sizeof...(Components) > 0,
                  "CommandBuffer::Create requires initial components - the "
                  "transaction form is the only creation semantic");
    auto lock = AcquireStreamLock();
    WorkerStream &stream = Stream();
    const u16 owner = CurrentModuleId();
    stream.ReserveCommands(1 + sizeof...(Components));
    stream.commands.push_back(Command{.op = Op::Create,
                                      .owner_module = owner,
                                      .payload_size = static_cast<u32>(sizeof...(Components))});
    (PushCreateDefaultPayload<Components>(stream, owner), ...);
  }

  /// Valued creation transaction: moves/copies initial component values into
  /// the arena and commits them in one archetype transition at flush.
  template <typename... Components>
    requires(sizeof...(Components) > 0)
  /// Create() from component values, which are copied or moved into the buffer now.
  void Create(Components &&...values) {
    static_assert(detail::AreTypesUnique<std::remove_cvref_t<Components>...>::value);
    auto lock = AcquireStreamLock();
    WorkerStream &stream = Stream();
    const u16 owner = CurrentModuleId();
    stream.ReserveCommands(1 + sizeof...(Components));
    stream.commands.push_back(Command{.op = Op::Create,
                                      .owner_module = owner,
                                      .payload_size = static_cast<u32>(sizeof...(Components))});
    (PushCreateValuePayload<std::remove_cvref_t<Components>>(stream, owner,
                                                             std::forward<Components>(values)),
     ...);
  }

  /// Create() of an empty entity that later commands can refer to.
  [[nodiscard]] DeferredEntity CreateDeferred() {
    auto lock = AcquireStreamLock();
    const u32 slot = CurrentSlot();
    WorkerStream &stream = StreamForSlot(slot);
    const DeferredEntity handle{.stream_index = slot, .local_index = stream.deferred_count++};
    stream.ReserveCommands(1);
    stream.commands.push_back(Command{.op = Op::Create,
                                      .owner_module = CurrentModuleId(),
                                      .entity_deferred = handle,
                                      .payload_size = 0u});
    return handle;
  }

  /// Deferred default-constructed Create<Components...>() returning a placeholder handle resolved
  /// at Flush().
  template <typename... Components>
    requires(sizeof...(Components) > 0)
  [[nodiscard]] DeferredEntity CreateDeferred() {
    static_assert(detail::AreTypesUnique<std::remove_cvref_t<Components>...>::value);
    auto lock = AcquireStreamLock();
    const u32 slot = CurrentSlot();
    WorkerStream &stream = StreamForSlot(slot);
    const DeferredEntity handle{.stream_index = slot, .local_index = stream.deferred_count++};
    const u16 owner = CurrentModuleId();
    stream.ReserveCommands(1 + sizeof...(Components));
    stream.commands.push_back(Command{.op = Op::Create,
                                      .owner_module = owner,
                                      .entity_deferred = handle,
                                      .payload_size = static_cast<u32>(sizeof...(Components))});
    (PushCreateDefaultPayload<Components>(stream, owner), ...);
    return handle;
  }

  /// Deferred valued Create(values...) returning a placeholder handle resolved at Flush().
  template <typename... Components>
    requires(sizeof...(Components) > 0)
  [[nodiscard]] DeferredEntity CreateDeferred(Components &&...values) {
    static_assert(detail::AreTypesUnique<std::remove_cvref_t<Components>...>::value);
    auto lock = AcquireStreamLock();
    const u32 slot = CurrentSlot();
    WorkerStream &stream = StreamForSlot(slot);
    const DeferredEntity handle{.stream_index = slot, .local_index = stream.deferred_count++};
    const u16 owner = CurrentModuleId();
    stream.ReserveCommands(1 + sizeof...(Components));
    stream.commands.push_back(Command{.op = Op::Create,
                                      .owner_module = owner,
                                      .entity_deferred = handle,
                                      .payload_size = static_cast<u32>(sizeof...(Components))});
    (PushCreateValuePayload<std::remove_cvref_t<Components>>(stream, owner,
                                                             std::forward<Components>(values)),
     ...);
    return handle;
  }

  /// Either kind of entity a command can name.
  struct Target {
    Target(Entity e) noexcept : entity(e) {}
    Target(DeferredEntity d) noexcept : deferred(d) {}
    Entity entity = {};
    DeferredEntity deferred = InvalidDeferredEntity;
  };

  /// Destroying an already dead entity is ignored at Flush().
  void Destroy(Target target) { Push(Op::Destroy, 0u, target); }

  /// Deferred add. Systems recording in parallel cannot see each other's records, so unlike
  /// World::Add this replaces a component that is already attached: the last record wins, exactly
  /// as with Set. The value is constructed now; commands on entities dead at Flush() are dropped.
  template <typename T, typename... Args> void Add(Entity entity, Args &&...args) {
    PushComponentOp<T>(entity, InvalidDeferredEntity, std::forward<Args>(args)...);
  }

  template <typename T, typename... Args> void Add(DeferredEntity entity, Args &&...args) {
    PushComponentOp<T>(InvalidEntity, entity, std::forward<Args>(args)...);
  }

  /// Same as Add().
  template <typename T, typename... Args> void Set(Entity entity, Args &&...args) {
    PushComponentOp<T>(entity, InvalidDeferredEntity, std::forward<Args>(args)...);
  }

  template <typename T, typename... Args> void Set(DeferredEntity entity, Args &&...args) {
    PushComponentOp<T>(InvalidEntity, entity, std::forward<Args>(args)...);
  }

  /// Deferred World::Remove.
  template <typename T> void Remove(Target entity) {
    Push(Op::Remove, ComponentIdFor<T>(), entity);
  }

  /// Deferred World::AddRelationById; ignored if either end is dead at Flush().
  template <typename Rel> void AddRelation(Target source, Target target) {
    Push(Op::AddRelation, RelationIdFor<Rel>(), source, target);
  }

  /// Deferred World::RemoveRelationById.
  template <typename Rel> void RemoveRelation(Target source, Target target) {
    Push(Op::RemoveRelation, RelationIdFor<Rel>(), source, target);
  }

  /// Creates all deferred entities with their components, then applies the records stream by stream
  /// and empties the buffer. Lifecycle hooks run during the flush; what they record is kept for the
  /// next Flush(), and a Flush() from inside one does nothing.
  void Flush(World &world) {
    if (flushing_)
      return;
    flushing_ = true;
    decltype(streams_) batch;
    batch.swap(streams_);

    // Pass 1: Allocate concrete entities for all live CreateDeferred handles
    // in deterministic stream order so subsequent commands (even across
    // streams) can resolve them immediately.
    std::array<std::vector<Entity>, kStreamCount> resolved{};
    for (u32 s = 0u; s < kStreamCount; ++s) {
      const auto &slot = batch[s];
      if (!slot || slot->commands.empty() || slot->deferred_count == 0u)
        continue;
      resolved[s].assign(slot->deferred_count, InvalidEntity);
      const size_t total = slot->commands.size();
      for (size_t i = 0u; i < total; ++i) {
        const Command &cmd = slot->commands[i];
        if (cmd.op == Op::Create) {
          if (cmd.entity_deferred.IsValid() && cmd.entity_deferred.stream_index == s &&
              cmd.entity_deferred.local_index < resolved[s].size()) {
            resolved[s][cmd.entity_deferred.local_index] = world.Create();
          }
          i += cmd.payload_size;
        }
      }
    }

    const auto resolve_entity = [&resolved](DeferredEntity deferred, Entity direct) noexcept {
      if (!deferred.IsValid())
        return direct;
      if (deferred.stream_index >= kStreamCount)
        return InvalidEntity;
      const auto &table = resolved[deferred.stream_index];
      if (deferred.local_index >= table.size())
        return InvalidEntity;
      return table[deferred.local_index];
    };

    std::vector<ComponentId> batch_ids;
    std::vector<size_t> batch_arch_indices;

    const auto commit_create = [&](WorkerStream &stream, size_t i, Entity created) {
      Command &cmd = stream.commands[i];
      const u32 count = cmd.payload_size;
      MOSAIC_CHECK(i + count < stream.commands.size(),
                   "CommandBuffer: Create transaction lost its payload records");
      if (count == 0u)
        return;

      if (!world.IsValid(created)) {
        for (u32 k = 1u; k <= count; ++k) {
          Command &sub = stream.commands[i + k];
          if (sub.payload) {
            sub.ops->destroy(sub.payload);
            sub.payload = nullptr;
          }
        }
        return;
      }

      batch_ids.clear();
      batch_arch_indices.clear();
      for (u32 k = 1u; k <= count; ++k) {
        Command &sub = stream.commands[i + k];
        if (sub.is_archetype) {
          world.ArchetypeStorageMutable().RegisterTypeInfo(sub.ops->type_info(sub.component));
          batch_ids.push_back(sub.component);
          batch_arch_indices.push_back(i + k);
        }
      }

      if (!batch_ids.empty()) {
        if (world.ArchetypeStorageMutable().IsInEmptyArchetype(created)) {
          std::sort(batch_ids.begin(), batch_ids.end());
          batch_ids.erase(std::unique(batch_ids.begin(), batch_ids.end()), batch_ids.end());
          const auto alloc = world.ArchetypeStorageMutable().AllocateBatchRow(created, batch_ids,
                                                                              world.CurrentTick());
          auto &arch = world.ArchetypeStorageMutable().ArchetypeAt(alloc.archetype_id);

          for (const size_t idx : batch_arch_indices) {
            Command &sub = stream.commands[idx];
            const u32 col = arch.FindColumn(sub.component);
            sub.ops->place_move(arch.columns[col].ElementPtr(alloc.row), sub.payload);
            sub.ops->destroy(sub.payload);
            sub.payload = nullptr;
          }
          for (const ComponentId cid : batch_ids)
            if (world.IsValid(created))
              world.NotifyComponentAddedById(cid, created);
        } else {
          for (const size_t idx : batch_arch_indices) {
            Command &sub = stream.commands[idx];
            if (world.IsValid(created))
              sub.ops->commit(world, created, sub.payload);
            sub.ops->destroy(sub.payload);
            sub.payload = nullptr;
          }
        }
      }

      for (u32 k = 1u; k <= count; ++k) {
        Command &sub = stream.commands[i + k];
        if (!sub.is_archetype) {
          if (world.IsValid(created))
            sub.ops->commit(world, created, sub.payload);
          sub.ops->destroy(sub.payload);
          sub.payload = nullptr;
        }
      }
    };

    // Pass 1b: Commit initial components for all CreateDeferred entities in
    // deterministic stream order before any cross-stream Add/Set/Remove runs.
    for (const auto &slot : batch) {
      if (!slot || slot->commands.empty() || slot->deferred_count == 0u)
        continue;
      WorkerStream &stream = *slot;
      const size_t total = stream.commands.size();
      for (size_t i = 0u; i < total; ++i) {
        const Command &cmd = stream.commands[i];
        if (cmd.op == Op::Create) {
          if (cmd.entity_deferred.IsValid()) {
            const Entity created = resolve_entity(cmd.entity_deferred, InvalidEntity);
            commit_create(stream, i, created);
          }
          i += cmd.payload_size;
        }
      }
    }

    // Pass 2: Commit all remaining commands in deterministic stream order.
    for (const auto &slot : batch) {
      if (!slot || slot->commands.empty())
        continue;
      WorkerStream &stream = *slot;
      const size_t total = stream.commands.size();

      for (size_t i = 0; i < total; ++i) {
        Command &cmd = stream.commands[i];
        switch (cmd.op) {
        case Op::Create: {
          if (!cmd.entity_deferred.IsValid()) {
            const Entity created = world.Create();
            commit_create(stream, i, created);
          }
          i += cmd.payload_size;
          break;
        }
        case Op::Add: {
          const Entity target = resolve_entity(cmd.entity_deferred, cmd.entity);
          if (world.IsValid(target))
            cmd.ops->commit(world, target, cmd.payload);
          cmd.ops->destroy(cmd.payload);
          cmd.payload = nullptr;
          break;
        }
        case Op::Remove: {
          // IsValid + RemoveById handles both Archetype and Sparse components
          // safely.
          const Entity target = resolve_entity(cmd.entity_deferred, cmd.entity);
          world.RemoveById(target, cmd.component);
          break;
        }
        case Op::Destroy: {
          const Entity target = resolve_entity(cmd.entity_deferred, cmd.entity);
          world.Destroy(target);
          break;
        }
        case Op::AddRelation: {
          const Entity src = resolve_entity(cmd.entity_deferred, cmd.entity);
          const Entity dst = resolve_entity(cmd.target_deferred, cmd.target);
          world.AddRelationById(cmd.component, src, dst);
          break;
        }
        case Op::RemoveRelation: {
          const Entity src = resolve_entity(cmd.entity_deferred, cmd.entity);
          const Entity dst = resolve_entity(cmd.target_deferred, cmd.target);
          world.RemoveRelationById(cmd.component, src, dst);
          break;
        }
        }
      }
      stream.Clear();
    }

    // Keep the arenas of streams nothing recorded into meanwhile.
    for (u32 s = 0u; s < kStreamCount; ++s)
      if (!streams_[s])
        streams_[s] = std::move(batch[s]);
    flushing_ = false;
  }

  /// Discards pending commands.
  void Clear() noexcept {
    for (auto &slot : streams_)
      if (slot)
        slot->Clear();
  }

  /// Drops pending commands recorded under `module_id`, including a whole creation if any part of
  /// it was, so nothing from an unloading module remains. A no-op for permanent modules.
  void ClearForModule(u16 module_id) noexcept {
    if (IsPermanentModule(module_id))
      return;
    for (auto &slot : streams_)
      if (slot)
        slot->ClearForModule(module_id);
  }

  /// Not synchronized with recording.
  [[nodiscard]] bool Empty() const noexcept {
    for (const auto &slot : streams_)
      if (slot && !slot->commands.empty())
        return false;
    return true;
  }

private:
  static constexpr size_t kMaxPayloadAlign = 64u;

  enum class Op : u8 { Add, Remove, Destroy, Create, AddRelation, RemoveRelation };

  struct CommandTypeOps {
    void (*commit)(World &, Entity, void *payload) = nullptr;
    void (*destroy)(void *payload) noexcept = nullptr;
    void (*place_move)(void *dst, void *payload) noexcept = nullptr;
    detail::ComponentTypeInfo (*type_info)(ComponentId) noexcept = nullptr;
  };

  struct Command {
    Op op = Op::Add;
    bool is_archetype = false;
    u16 owner_module = 0u;
    u32 component = 0; // ComponentId or RelationId
    Entity entity = {};
    Entity target = {}; // target entity for relation commands
    DeferredEntity entity_deferred = InvalidDeferredEntity;
    DeferredEntity target_deferred = InvalidDeferredEntity;
    void *payload = nullptr;
    const CommandTypeOps *ops = nullptr;
    u32 payload_size = 0; // bytes; component count on a Create record
  };

  struct alignas(64) WorkerStream {
    struct AlignedDeleter {
      void operator()(std::byte *ptr) const noexcept {
        if (ptr)
          ::operator delete(ptr, std::align_val_t{kMaxPayloadAlign});
      }
    };

    struct PayloadBlock {
      std::unique_ptr<std::byte, AlignedDeleter> data;
      u64 capacity = 0;
      u64 used = 0;
    };

    std::vector<Command> commands;
    std::vector<PayloadBlock> blocks;
    size_t current_block = 0;
    u32 deferred_count = 0u;

    ~WorkerStream() { Clear(); }

    void ReserveCommands(size_t extra) {
      const size_t required = commands.size() + extra;
      if (required > commands.capacity())
        commands.reserve(std::max(required, std::max<size_t>(64, commands.capacity() * 2)));
    }

    void Clear() noexcept {
      for (const Command &cmd : commands)
        if (cmd.payload && cmd.ops)
          cmd.ops->destroy(cmd.payload);
      commands.clear();
      for (PayloadBlock &block : blocks)
        block.used = 0;
      current_block = 0;
      deferred_count = 0u;
    }

    void ClearForModule(u16 module_id) noexcept {
      if (commands.empty())
        return;
      const size_t total = commands.size();
      size_t dst = 0u;
      for (size_t i = 0u; i < total; ++i) {
        Command &cmd = commands[i];
        if (cmd.op == Op::Create) {
          const u32 count = cmd.payload_size;
          const size_t span_end = std::min(total, i + 1u + static_cast<size_t>(count));
          bool drop = (cmd.owner_module == module_id);
          if (!drop) {
            for (size_t k = i + 1u; k < span_end; ++k) {
              if (commands[k].owner_module == module_id) {
                drop = true;
                break;
              }
            }
          }
          if (drop) {
            for (size_t k = i + 1u; k < span_end; ++k) {
              if (commands[k].payload && commands[k].ops) {
                commands[k].ops->destroy(commands[k].payload);
                commands[k].payload = nullptr;
              }
            }
          } else {
            for (size_t k = i; k < span_end; ++k) {
              if (dst != k)
                commands[dst] = commands[k];
              ++dst;
            }
          }
          i = span_end - 1u;
          continue;
        }

        if (cmd.owner_module == module_id) {
          if (cmd.payload && cmd.ops) {
            cmd.ops->destroy(cmd.payload);
            cmd.payload = nullptr;
          }
          continue;
        }
        if (dst != i)
          commands[dst] = cmd;
        ++dst;
      }
      commands.resize(dst);
      if (commands.empty()) {
        for (PayloadBlock &block : blocks)
          block.used = 0;
        current_block = 0;
        deferred_count = 0u;
      }
    }

    void *ReservePayload(u32 size, u32 align) {
      for (;;) {
        if (current_block == blocks.size()) {
          const u64 capacity = std::max<u64>(16 * 1024, size);
          auto *raw = static_cast<std::byte *>(
              ::operator new(capacity, std::align_val_t{kMaxPayloadAlign}));
          blocks.push_back(
              PayloadBlock{std::unique_ptr<std::byte, AlignedDeleter>(raw), capacity, 0});
        }
        PayloadBlock &block = blocks[current_block];
        const u64 aligned = AlignUp(block.used, static_cast<u64>(align));
        if (aligned + size <= block.capacity) {
          block.used = aligned + size;
          return block.data.get() + aligned;
        }
        ++current_block;
      }
    }
  };

  static constexpr u32 kStreamCount = 64;
  static constexpr u32 kExternalStreamIndex = kStreamCount - 1;

  [[nodiscard]] u32 CurrentSlot() const noexcept {
    const u32 worker = jobsystem::GetCurrentWorkerIndex();
    return (worker == U32_MAX || worker >= kExternalStreamIndex) ? kExternalStreamIndex : worker;
  }

  // Zero-cost guard: locks external_mutex_ ONLY for non-jobsystem threads.
  [[nodiscard]] std::unique_lock<std::mutex> AcquireStreamLock() {
    if (CurrentSlot() == kExternalStreamIndex)
      return std::unique_lock<std::mutex>(external_mutex_);
    return {};
  }

  [[nodiscard]] WorkerStream &StreamForSlot(u32 slot) {
    if (!streams_[slot])
      streams_[slot] = std::make_unique<WorkerStream>();
    return *streams_[slot];
  }

  [[nodiscard]] WorkerStream &Stream() { return StreamForSlot(CurrentSlot()); }

  void Push(Op op, u32 id, Target source, Target target = Entity{}) {
    auto lock = AcquireStreamLock();
    Stream().commands.push_back(Command{.op = op,
                                        .owner_module = CurrentModuleId(),
                                        .component = id,
                                        .entity = source.entity,
                                        .target = target.entity,
                                        .entity_deferred = source.deferred,
                                        .target_deferred = target.deferred});
  }

  template <typename T, typename... Args>
  void PushComponentOp(Entity entity, DeferredEntity deferred, Args &&...args) {
    static_assert(alignof(T) <= kMaxPayloadAlign,
                  "Component alignment exceeds the 64-byte command arena alignment");
    auto lock = AcquireStreamLock();
    WorkerStream &stream = Stream();
    stream.ReserveCommands(1);
    void *slot = stream.ReservePayload(static_cast<u32>(sizeof(T)), static_cast<u32>(alignof(T)));
    ::new (slot) T(std::forward<Args>(args)...);
    stream.commands.push_back(
        Command{.op = Op::Add,
                .is_archetype = (ComponentStorageMode<T>() == StorageMode::Archetype),
                .owner_module = CurrentModuleId(),
                .component = ComponentIdFor<T>(),
                .entity = entity,
                .entity_deferred = deferred,
                .payload = slot,
                .ops = OpsFor<T>(),
                .payload_size = static_cast<u32>(sizeof(T))});
  }

  template <typename T> static void Commit(World &world, Entity entity, void *payload) {
    T *component = static_cast<T *>(payload);
    world.Set<T>(entity, std::move(*component));
  }

  template <typename T> static void DestroyPayload(void *payload) noexcept {
    std::destroy_at(static_cast<T *>(payload));
  }

  template <typename T> static void PlaceMovePayload(void *dst, void *payload) noexcept {
    static_assert(ComponentType<T>, "CommandBuffer payloads must be movable component types");
    ::new (dst) T(std::move(*static_cast<T *>(payload)));
  }

  template <typename T> static detail::ComponentTypeInfo GetTypeInfo(ComponentId id) noexcept {
    if constexpr (ComponentStorageMode<T>() == StorageMode::Archetype) {
      return detail::MakeComponentTypeInfo<T>(id);
    } else {
      return detail::ComponentTypeInfo{};
    }
  }

  template <typename T> [[nodiscard]] static const CommandTypeOps *OpsFor() noexcept {
    static constexpr CommandTypeOps kOps{
        .commit = &Commit<T>,
        .destroy = &DestroyPayload<T>,
        .place_move = &PlaceMovePayload<T>,
        .type_info = &GetTypeInfo<T>,
    };
    return &kOps;
  }

  template <typename T> static void PushCreateDefaultPayload(WorkerStream &stream, u16 owner) {
    static_assert(alignof(T) <= kMaxPayloadAlign,
                  "Component alignment exceeds the 64-byte command arena alignment");
    void *slot = stream.ReservePayload(static_cast<u32>(sizeof(T)), static_cast<u32>(alignof(T)));
    ::new (slot) T();
    stream.commands.push_back(
        Command{.op = Op::Add,
                .is_archetype = (ComponentStorageMode<T>() == StorageMode::Archetype),
                .owner_module = owner,
                .component = ComponentIdFor<T>(),
                .payload = slot,
                .ops = OpsFor<T>(),
                .payload_size = static_cast<u32>(sizeof(T))});
  }

  template <typename T, typename U>
  static void PushCreateValuePayload(WorkerStream &stream, u16 owner, U &&value) {
    static_assert(alignof(T) <= kMaxPayloadAlign,
                  "Component alignment exceeds the 64-byte command arena alignment");
    void *slot = stream.ReservePayload(static_cast<u32>(sizeof(T)), static_cast<u32>(alignof(T)));
    ::new (slot) T(std::forward<U>(value));
    stream.commands.push_back(
        Command{.op = Op::Add,
                .is_archetype = (ComponentStorageMode<T>() == StorageMode::Archetype),
                .owner_module = owner,
                .component = ComponentIdFor<T>(),
                .payload = slot,
                .ops = OpsFor<T>(),
                .payload_size = static_cast<u32>(sizeof(T))});
  }

  std::array<std::unique_ptr<WorkerStream>, kStreamCount> streams_{};
  std::mutex external_mutex_;
  bool flushing_ = false;
};

} // namespace mosaic::ecs
