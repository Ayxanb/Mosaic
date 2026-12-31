#include "platform_log.hpp"
#include <mosaic/platform/events.hpp>

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mosaic::events {

struct Listener {
  void *owner = nullptr;
  detail::ErasedHandler handler;
  u64 generation = 0u; /* unique to this registration */
};

struct Bus {
  std::mutex mutex;
  std::vector<std::vector<Listener>> per_type; /* indexed by type id */
  std::unordered_map<TypeId, u32> type_to_id;
  u32 next_id = 0;
  u64 next_generation = 1u;
};
Bus &GetBus() {
  static Bus b;
  return b;
}

u32 detail::RegisterEventTypeID(TypeId type) {
  Bus &b = GetBus();
  std::scoped_lock lock(b.mutex);

  if (auto it = b.type_to_id.find(type); it != b.type_to_id.end())
    return it->second;

  const u32 id = b.next_id++;
  b.type_to_id.emplace(type, id);
  if (id >= b.per_type.size())
    b.per_type.resize(id + 1);
  return id;
}

bool Initialize() {
  MOSAIC_LOG_DEBUG(logcat::LogEvents, "Event bus started");
  return true;
}

void Shutdown() {
  Bus &b = GetBus();
  std::scoped_lock lock(b.mutex);
  for (auto &slot : b.per_type)
    slot.clear();
  MOSAIC_LOG_DEBUG(logcat::LogEvents, "Event bus stopped");
}

bool detail::RegisterRaw(u32 type_id, void *listener, ErasedHandler handler) {
  if (!listener)
    return false;
  Bus &b = GetBus();
  std::scoped_lock lock(b.mutex);
  if (type_id >= b.per_type.size())
    b.per_type.resize(type_id + 1);

  auto &slot = b.per_type[type_id];
  if (std::any_of(slot.begin(), slot.end(),
                  [listener](const Listener &l) { return l.owner == listener; })) {
    MOSAIC_LOG_WARN(logcat::LogEvents,
                    "Listener already subscribed to event type {}; ignoring duplicate registration",
                    type_id);
    return false;
  }
  const u64 generation = b.next_generation++;
  slot.push_back({listener, std::move(handler), generation});
  return true;
}

bool detail::UnregisterRaw(u32 type_id, void *listener) {
  Bus &b = GetBus();
  std::scoped_lock lock(b.mutex);
  if (type_id >= b.per_type.size())
    return false;

  auto &slot = b.per_type[type_id];
  auto it = std::find_if(slot.begin(), slot.end(),
                         [listener](const Listener &l) { return l.owner == listener; });
  if (it == slot.end())
    return false;

  /* Swap-erase, order not guaranteed. */
  *it = std::move(slot.back());
  slot.pop_back();
  return true;
}

void UnregisterAll(void *listener) {
  Bus &b = GetBus();
  std::scoped_lock lock(b.mutex);
  for (auto &slot : b.per_type) {
    std::erase_if(slot, [listener](const Listener &l) { return l.owner == listener; });
  }
}

void detail::DispatchRaw(u32 type_id, const void *event) {
  Bus &b = GetBus();

  constexpr u64 kInlineCapacity = 32;
  u64 inline_buffer[kInlineCapacity];
  std::vector<u64> heap_buffer;
  u64 *generations = inline_buffer;
  u64 count = 0;
  {
    std::scoped_lock lock(b.mutex);
    if (type_id >= b.per_type.size())
      return;
    const auto &slot = b.per_type[type_id];
    count = slot.size();
    if (count > kInlineCapacity) {
      heap_buffer.resize(count);
      generations = heap_buffer.data();
    }
    for (u64 i = 0; i < count; ++i)
      generations[i] = slot[i].generation;
  }

  for (u64 i = 0; i < count; ++i) {
    ErasedHandler handler;
    {
      std::scoped_lock lock(b.mutex);
      const auto &slot = b.per_type[type_id];
      const auto it = std::ranges::find(slot, generations[i], &Listener::generation);
      if (it == slot.end())
        continue; /* an earlier handler removed it */
      handler = it->handler;
    }
    if (handler(event))
      return;
  }
}

} /* namespace mosaic::events */
