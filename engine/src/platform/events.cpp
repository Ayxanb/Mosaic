#include "platform_log.hpp"
#include <mosaic/platform/events.hpp>

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mosaic::events {

struct Listener {
  void *owner;
  ErasedHandler handler;
};

struct Bus {
  std::mutex mutex;
  std::vector<std::vector<Listener>> per_type; /* indexed by type id */
  std::unordered_map<TypeId, u32> type_to_id;
  u32 next_id = 0;
  bool initialized = false;
};
Bus &GetBus() {
  static Bus b;
  return b;
}

u32 RegisterEventTypeID(TypeId type) {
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
  Bus &b = GetBus();
  std::scoped_lock lock(b.mutex);
  b.initialized = true;
  LOG_DEBUG(logcat::LogEvents, "Event bus started");
  return true;
}

void Shutdown() {
  Bus &b = GetBus();
  std::scoped_lock lock(b.mutex);
  for (auto &slot : b.per_type)
    slot.clear();
  b.initialized = false;
  LOG_DEBUG(logcat::LogEvents, "Event bus stopped");
}

bool RegisterRaw(u32 type_id, void *listener, ErasedHandler handler) {
  if (!listener)
    return false;
  Bus &b = GetBus();
  std::scoped_lock lock(b.mutex);
  if (type_id >= b.per_type.size())
    b.per_type.resize(type_id + 1);

  auto &slot = b.per_type[type_id];
  if (std::any_of(slot.begin(), slot.end(),
                  [listener](const Listener &l) { return l.owner == listener; })) {
    LOG_WARN(logcat::LogEvents,
             "Listener already subscribed to event type {}; ignoring duplicate registration",
             type_id);
    return false;
  }
  slot.push_back({listener, std::move(handler)});
  return true;
}

bool UnregisterRaw(u32 type_id, void *listener) {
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
    slot.erase(std::remove_if(slot.begin(), slot.end(),
                              [listener](const Listener &l) { return l.owner == listener; }),
               slot.end());
  }
}

void DispatchRaw(u32 type_id, const void *event) noexcept {
  Bus &b = GetBus();

  constexpr u64 kInlineCapacity = 32;
  Listener inline_buffer[kInlineCapacity];
  std::vector<Listener> heap_buffer;
  const Listener *dispatch_ptr = nullptr;
  u64 count = 0;

  {
    std::scoped_lock lock(b.mutex);
    if (type_id >= b.per_type.size())
      return;
    const auto &slot = b.per_type[type_id];
    count = slot.size();
    if (count <= kInlineCapacity) {
      for (u64 i = 0; i < count; ++i) {
        inline_buffer[i] = slot[i];
      }
      dispatch_ptr = inline_buffer;
    } else {
      heap_buffer = slot;
      dispatch_ptr = heap_buffer.data();
    }
  }

  for (u64 i = 0; i < count; ++i) {
    if (dispatch_ptr[i].handler(event))
      return;
  }
}

} /* namespace mosaic::events */
