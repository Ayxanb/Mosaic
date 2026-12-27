#pragma once

// Frame-deferred, double-buffered gameplay event channels.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/core/module_id.hpp>

namespace mosaic::ecs {

/// FNV-1a of the event's stable name, so the engine and a reloaded module agree on channel
/// identity.
[[nodiscard]] constexpr u64 EventNameHash(std::string_view s) noexcept { return base::Fnv1a64(s); }

/// Dense process-wide channel id for a name hash. Thread-safe; a new name while the registries are
/// frozen is fatal.
MOSAIC_ECS_API u32 RegisterEventChannelId(u64 name_hash) noexcept;

/// Events are trivially copyable, so that no destructor lives in an unloadable module, not
/// over-aligned, and name themselves with `static constexpr std::string_view kEventName`.
template <typename E>
concept FrameEvent = std::is_trivially_copyable_v<E> && alignof(E) <= alignof(std::max_align_t) &&
                     requires { std::string_view{E::kEventName}; };

template <FrameEvent E> MOSAIC_INLINE u32 EventChannelIdFor() {
  static const u32 id = RegisterEventChannelId(EventNameHash(E::kEventName));
  return id;
}

/// Double-buffered event channels: events published before a SwapBuffers() are readable until the
/// next one. The owner of the queue calls SwapBuffers(); EcsRuntime owns one and swaps it each
/// step.
class EventQueue {
public:
  EventQueue() {
    for (auto &slot : fast_slots_)
      slot.store(nullptr, std::memory_order_relaxed);
  }
  EventQueue(const EventQueue &) = delete;
  EventQueue &operator=(const EventQueue &) = delete;

  /// Moves must happen at a frame boundary (no concurrent Publish/Read).
  EventQueue(EventQueue &&other) noexcept { MoveFrom(std::move(other)); }
  EventQueue &operator=(EventQueue &&other) noexcept {
    if (this != &other)
      MoveFrom(std::move(other));
    return *this;
  }

  /// Thread-safe: job workers append without locking, other threads lock the channel. Two event
  /// types sharing a name with different size or alignment is fatal.
  template <FrameEvent E> void Publish(const E &e) {
    Channel *base = GetOrCreateChannel<E>(EventChannelIdFor<E>());
    MOSAIC_CHECK(base->elem_size == sizeof(E) && base->elem_align == alignof(E),
                 "EventQueue: a stable event name was reused with a different layout");
    auto *ch = base;

    const u32 worker = jobsystem::GetCurrentWorkerIndex();
    const u16 owner = CurrentModuleId();

    if (worker < ch->worker_slot_count) {
      auto &stream = ch->worker_streams[worker];
      stream.Append(&e, sizeof(E));
      stream.owners.push_back(owner);
    } else {
      std::scoped_lock lock(ch->external_mutex);
      ch->external_stream.Append(&e, sizeof(E));
      ch->external_stream.owners.push_back(owner);
    }
  }

  /// Events from before the last SwapBuffers(), ordered by publishing worker, not by time. Safe
  /// alongside Publish(); lock-free for the first 256 channel ids. The span is valid until the next
  /// SwapBuffers(), Clear() or ClearForModule().
  template <FrameEvent E> [[nodiscard]] std::span<const E> Read() const {
    const u32 id = EventChannelIdFor<E>();
    const Channel *base = FindChannel(id);
    if (!base)
      return {};
    MOSAIC_CHECK(base->elem_size == sizeof(E) && base->elem_align == alignof(E),
                 "EventQueue: event layout differs from its published channel");
    const auto *ch = base;
    const size_t count = ch->read_owners.size();
    if (count == 0u || ch->read_buf.Empty())
      return {};
#if defined(__cpp_lib_start_lifetime_as) && __cpp_lib_start_lifetime_as >= 202207L
    const E *ptr =
        std::start_lifetime_as_array<E>(static_cast<const void *>(ch->read_buf.data), count);
#else
    const E *ptr = std::launder(reinterpret_cast<const E *>(ch->read_buf.data));
#endif
    return {ptr, count};
  }

  /// Call at a frame boundary with no concurrent Publish() or Read(): drops the readable events and
  /// makes the pending ones readable.
  void SwapBuffers() {
    for (const auto &ch : owned_channels_) {
      if (ch)
        ch->SwapBuffers();
    }
  }

  /// Drops readable and pending events; same quiescence rule as SwapBuffers().
  void Clear() {
    for (const auto &ch : owned_channels_) {
      if (ch)
        ch->Clear();
    }
  }

  /// Drops one module's readable and pending events before it is unloaded. A no-op for permanent
  /// modules.
  void ClearForModule(u16 owner_module) {
    if (IsPermanentModule(owner_module))
      return;
    for (const auto &ch : owned_channels_) {
      if (ch)
        ch->ClearForModule(owner_module);
    }
  }

private:
  static constexpr u32 kFastSlotCount = 256u;

  // Raw max_align_t-aligned byte buffer without zero-initialization on append,
  // ensuring every FrameEvent type satisfies alignment requirements without UB.
  struct AlignedByteBuffer {
    static constexpr size_t kAlign = alignof(std::max_align_t);

    std::byte *data = nullptr;
    size_t size = 0u;
    size_t capacity = 0u;

    AlignedByteBuffer() noexcept = default;
    ~AlignedByteBuffer() noexcept { Release(); }

    AlignedByteBuffer(const AlignedByteBuffer &) = delete;
    AlignedByteBuffer &operator=(const AlignedByteBuffer &) = delete;

    AlignedByteBuffer(AlignedByteBuffer &&other) noexcept
        : data(other.data), size(other.size), capacity(other.capacity) {
      other.data = nullptr;
      other.size = 0u;
      other.capacity = 0u;
    }

    AlignedByteBuffer &operator=(AlignedByteBuffer &&other) noexcept {
      if (this != &other) {
        Release();
        data = other.data;
        size = other.size;
        capacity = other.capacity;
        other.data = nullptr;
        other.size = 0u;
        other.capacity = 0u;
      }
      return *this;
    }

    void Reserve(size_t required) {
      if (required <= capacity)
        return;
      const size_t next_cap = std::max(required, std::max<size_t>(64u, capacity * 2u));
      auto *next = static_cast<std::byte *>(::operator new(next_cap, std::align_val_t{kAlign}));
      if (size > 0u)
        std::memcpy(next, data, size);
      Release();
      data = next;
      capacity = next_cap;
    }

    void AppendRaw(const void *src, size_t bytes) {
      if (bytes == 0u)
        return;
      Reserve(size + bytes);
      std::memcpy(data + size, src, bytes);
      size += bytes;
    }

    void Clear() noexcept { size = 0u; }
    void Truncate(size_t new_size) noexcept { size = new_size; }
    [[nodiscard]] bool Empty() const noexcept { return size == 0u; }

  private:
    void Release() noexcept {
      if (data) {
        ::operator delete(data, std::align_val_t{kAlign});
        data = nullptr;
      }
      capacity = 0u;
    }
  };

  struct Channel {
    u32 id = 0u;
    u32 elem_size = 0u;
    u32 elem_align = 0u;
    u32 worker_slot_count = 0u;

    // No module-owned vtables or template deleters survive a reload.
    struct alignas(64) WriteStream {
      AlignedByteBuffer buf;
      std::vector<u16> owners;
      void Append(const void *event, size_t bytes) { buf.AppendRaw(event, bytes); }
    };

    AlignedByteBuffer read_buf;
    std::vector<u16> read_owners;
    std::unique_ptr<WriteStream[]> worker_streams;
    std::mutex external_mutex;
    WriteStream external_stream;

    Channel(u32 channel_id, u32 size, u32 alignment)
        : id(channel_id), elem_size(size), elem_align(alignment),
          worker_slot_count(jobsystem::GetWorkerCount() + 1u),
          worker_streams(std::make_unique<WriteStream[]>(worker_slot_count)) {}

    void SwapBuffers() {
      read_buf.Clear();
      read_owners.clear();

      size_t total_bytes = external_stream.buf.size;
      size_t total_events = external_stream.owners.size();
      for (u32 i = 0u; i < worker_slot_count; ++i) {
        total_bytes += worker_streams[i].buf.size;
        total_events += worker_streams[i].owners.size();
      }
      read_buf.Reserve(total_bytes);
      read_owners.reserve(total_events);

      auto merge = [&](WriteStream &ws) {
        if (ws.owners.empty())
          return;
        read_buf.AppendRaw(ws.buf.data, ws.buf.size);
        read_owners.insert(read_owners.end(), ws.owners.begin(), ws.owners.end());
        ws.buf.Clear();
        ws.owners.clear();
      };
      for (u32 i = 0u; i < worker_slot_count; ++i)
        merge(worker_streams[i]);
      merge(external_stream);
    }

    void Clear() noexcept {
      read_buf.Clear();
      read_owners.clear();
      for (u32 i = 0u; i < worker_slot_count; ++i) {
        worker_streams[i].buf.Clear();
        worker_streams[i].owners.clear();
      }
      external_stream.buf.Clear();
      external_stream.owners.clear();
    }

    void ClearForModule(u16 owner_module) noexcept {
      CompactStream(read_buf, read_owners, owner_module);
      for (u32 i = 0u; i < worker_slot_count; ++i)
        CompactStream(worker_streams[i].buf, worker_streams[i].owners, owner_module);
      CompactStream(external_stream.buf, external_stream.owners, owner_module);
    }

  private:
    void CompactStream(AlignedByteBuffer &buf, std::vector<u16> &owners,
                       u16 owner_module) noexcept {
      if (owners.empty())
        return;
      u32 dst = 0u;
      for (u32 i = 0u; i < static_cast<u32>(owners.size()); ++i) {
        if (owners[i] == owner_module)
          continue;
        if (dst != i) {
          std::memmove(buf.data + size_t(dst) * elem_size, buf.data + size_t(i) * elem_size,
                       elem_size);
          owners[dst] = owners[i];
        }
        ++dst;
      }
      buf.Truncate(size_t(dst) * elem_size);
      owners.resize(dst);
    }
  };

  [[nodiscard]] const Channel *FindChannel(u32 id) const noexcept {
    if (id < kFastSlotCount)
      return fast_slots_[id].load(std::memory_order_acquire);
    std::scoped_lock lock(create_mutex_);
    const auto it = overflow_slots_.find(id);
    return it == overflow_slots_.end() ? nullptr : it->second;
  }

  template <FrameEvent E> Channel *GetOrCreateChannel(u32 id) {
    if (id < kFastSlotCount) {
      if (Channel *existing = fast_slots_[id].load(std::memory_order_acquire))
        return existing;
    }
    std::scoped_lock lock(create_mutex_);
    if (id < kFastSlotCount) {
      if (Channel *existing = fast_slots_[id].load(std::memory_order_relaxed))
        return existing;
    } else {
      if (const auto it = overflow_slots_.find(id); it != overflow_slots_.end())
        return it->second;
    }

    auto ch =
        std::make_unique<Channel>(id, static_cast<u32>(sizeof(E)), static_cast<u32>(alignof(E)));
    Channel *raw = ch.get();
    owned_channels_.push_back(std::move(ch));
    if (id < kFastSlotCount) {
      fast_slots_[id].store(raw, std::memory_order_release);
    } else {
      overflow_slots_.emplace(id, raw);
    }
    return raw;
  }

  void MoveFrom(EventQueue &&other) noexcept {
    owned_channels_ = std::move(other.owned_channels_);
    overflow_slots_.clear();
    for (auto &slot : fast_slots_)
      slot.store(nullptr, std::memory_order_relaxed);
    for (const auto &ch : owned_channels_) {
      if (!ch)
        continue;
      if (ch->id < kFastSlotCount) {
        fast_slots_[ch->id].store(ch.get(), std::memory_order_relaxed);
      } else {
        overflow_slots_.emplace(ch->id, ch.get());
      }
    }
    for (auto &slot : other.fast_slots_)
      slot.store(nullptr, std::memory_order_relaxed);
    other.overflow_slots_.clear();
  }

  std::array<std::atomic<Channel *>, kFastSlotCount> fast_slots_{};
  std::unordered_map<u32, Channel *> overflow_slots_;
  std::vector<std::unique_ptr<Channel>> owned_channels_;
  mutable std::mutex create_mutex_;
};

} // namespace mosaic::ecs
