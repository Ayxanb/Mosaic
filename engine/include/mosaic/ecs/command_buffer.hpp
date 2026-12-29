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

  /// Create() from component values, which are copied or moved into the buffer now.
  template <typename... Components>
    requires(sizeof...(Components) > 0)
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

  /// Destroying an already dead entity is ignored at Flush().
  void Destroy(Entity target) { Push(Op::Destroy, 0u, target); }

  /// Deferred add. Systems recording in parallel cannot see each other's records, so unlike
  /// World::Add this replaces a component that is already attached: the last record wins, exactly
  /// as with Set. The value is constructed now; commands on entities dead at Flush() are dropped.
  template <typename T, typename... Args> void Add(Entity entity, Args &&...args) {
    PushComponentOp<T>(entity, std::forward<Args>(args)...);
  }
  template <typename T> void Add(Entity entity, T &&value) {
    PushComponentOp<T>(entity, std::move(value));
  }

  /// Same as Add().
  template <typename T, typename... Args> void Set(Entity entity, Args &&...args) {
    PushComponentOp<T>(entity, std::forward<Args>(args)...);
  }
  template <typename T> void Set(Entity entity, T &&value) {
    PushComponentOp<T>(entity, std::move(value));
  }

  /// Deferred World::Remove.
  template <typename T> void Remove(Entity entity) {
    Push(Op::Remove, ComponentIdFor<T>(), entity);
  }

  /// Deferred World::AddRelationById; ignored if either end is dead at Flush().
  template <typename Rel> void AddRelation(Entity source, Entity target) {
    Push(Op::AddRelation, RelationIdFor<Rel>(), source, target);
  }

  /// Deferred World::RemoveRelationById.
  template <typename Rel> void RemoveRelation(Entity source, Entity target) {
    Push(Op::RemoveRelation, RelationIdFor<Rel>(), source, target);
  }

  /// Applies the records stream by stream and empties the buffer. Lifecycle hooks run during the
  /// flush; what they record is kept for the next Flush(), and a Flush() from inside one does
  /// nothing.
  void Flush(World &world) {
    if (flushing_)
      return;
    flushing_ = true;
    decltype(streams_) batch;
    batch.swap(streams_);

    std::vector<ComponentId> batch_ids;
    std::vector<size_t> batch_arch_indices;

    const auto commit_create = [&](WorkerStream &stream, size_t i, Entity created) {
      Command &cmd = stream.commands[i];
      const u32 count = cmd.payload_size;
      MOSAIC_CHECK(i + count < stream.commands.size(),
                   "CommandBuffer: Create transaction lost its payload records");
      if (count == 0u)
        return;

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

    // Streams replay in index order, so equal recordings give equal worlds.
    for (const auto &slot : batch) {
      if (!slot || slot->commands.empty())
        continue;
      WorkerStream &stream = *slot;
      const size_t total = stream.commands.size();

      for (size_t i = 0; i < total; ++i) {
        Command &cmd = stream.commands[i];
        switch (cmd.op) {
        case Op::Create: {
          commit_create(stream, i, world.Create());
          i += cmd.payload_size;
          break;
        }
        case Op::Add: {
          if (world.IsValid(cmd.entity))
            cmd.ops->commit(world, cmd.entity, cmd.payload);
          cmd.ops->destroy(cmd.payload);
          cmd.payload = nullptr;
          break;
        }
        case Op::Remove: {
          // IsValid + RemoveById handles both Archetype and Sparse components
          // safely.
          world.RemoveById(cmd.entity, cmd.component);
          break;
        }
        case Op::Destroy: {
          world.Destroy(cmd.entity);
          break;
        }
        case Op::AddRelation: {
          world.AddRelationById(cmd.component, cmd.entity, cmd.target);
          break;
        }
        case Op::RemoveRelation: {
          world.RemoveRelationById(cmd.component, cmd.entity, cmd.target);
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

  [[nodiscard]] WorkerStream &Stream() {
    std::unique_ptr<WorkerStream> &stream = streams_[CurrentSlot()];
    if (!stream)
      stream = std::make_unique<WorkerStream>();
    return *stream;
  }

  void Push(Op op, u32 id, Entity source, Entity target = {}) {
    auto lock = AcquireStreamLock();
    Stream().commands.push_back(Command{.op = op,
                                        .owner_module = CurrentModuleId(),
                                        .component = id,
                                        .entity = source,
                                        .target = target});
  }

  template <typename T, typename... Args> void PushComponentOp(Entity entity, Args &&...args) {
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
