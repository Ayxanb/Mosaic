#pragma once

// Typed application events (window, input, quit) plus a small pub/sub
// dispatcher: subsystems dispatch an event by type and listeners
// Register<E>(this, fn); a handler that returns true consumes the event and
// stops propagation.

#include <string>
#include <string_view>
#include <type_traits>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/inplace_function.hpp>
#include <mosaic/base/type_id.hpp>
#include <mosaic/platform/input.hpp>

namespace mosaic::events {

struct Quit {};

struct WindowResized {
  u32 width;
  u32 height;
  u32 window_id;
  bool is_minimized;
  bool is_maximized;
};
struct WindowMoved {
  i32 x, y;
  u32 window_id;
};
struct WindowFocusGained {
  u32 window_id;
};
struct WindowFocusLost {
  u32 window_id;
};
struct WindowClosed {
  u32 window_id;
};

struct KeyPressed {
  input::Keys key;
  bool repeat = false;
};
struct KeyReleased {
  input::Keys key;
};

struct MouseButtonPressed {
  input::Buttons button;
};
struct MouseButtonReleased {
  input::Buttons button;
};
struct MouseMoved {
  i32 x, y;
};
/// The pointer went out of a window. The position that input reports stays where it was.
struct MouseLeft {
  u32 window_id;
};
struct MouseScrolled {
  i32 delta;
};
struct MouseHScrolled {
  i32 delta;
};

/// Committed UTF-8 text from keyboard or IME.
struct TextInput {
  std::string text;
};
/// Active IME pre-edit composition string with selection range in characters.
struct TextEditing {
  std::string text;
  i32 start = 0;
  i32 length = 0;
};

/// Process-wide id for an event name; the same name yields the same id.
MOSAIC_PLATFORM_API u32 RegisterEventTypeID(std::string_view stable_name);

template <typename E> MOSAIC_INLINE u32 EventTypeID() {
  static const u32 s_id = RegisterEventTypeID(
#if defined(MOSAIC_COMPILER_CLANG) || defined(MOSAIC_COMPILER_GCC)
      __PRETTY_FUNCTION__
#elif defined(MOSAIC_COMPILER_MSVC)
      __FUNCSIG__
#else
      std::to_string(mosaic::TypeIdOf<E>())
#endif
  );
  return s_id;
}

using ErasedHandler = mosaic::InplaceFunction<bool(const void *), 64>;

/// One handler per listener and type: false for a null or already registered listener.
MOSAIC_PLATFORM_API bool RegisterRaw(u32 type_id, void *listener, ErasedHandler handler);
/// False if the listener was not registered. Changes the order of the remaining handlers.
MOSAIC_PLATFORM_API bool UnregisterRaw(u32 type_id, void *listener);
/// Calls the handlers registered when dispatch began, on the calling thread and outside the lock,
/// until one returns true. Unregistering during dispatch does not stop a call already pending.
/// Handler order is unspecified after any removal.
MOSAIC_PLATFORM_API void DispatchRaw(u32 type_id, const void *event) noexcept;
/// Removes a listener from every event type.
MOSAIC_PLATFORM_API void UnregisterAll(void *listener);

MOSAIC_PLATFORM_API bool Initialize();
/// Drops all registrations. The bus is process-wide and thread-safe.
MOSAIC_PLATFORM_API void Shutdown();

/// Register `listener` to event E. fn must be callable as bool(const E&); returns true to consume
/// (stop propagation).
template <typename E, typename F> bool Register(void *listener, F &&fn) {
  static_assert(std::is_class_v<E>, "events::Register<E>: E must be a class type");
  static_assert(std::is_copy_constructible_v<std::decay_t<F>>,
                "events::Register<E>: handler must be copy-constructible");
  return RegisterRaw(EventTypeID<E>(), listener, [f = std::forward<F>(fn)](const void *p) -> bool {
    return f(*static_cast<const E *>(p));
  });
}

template <typename E> bool Unregister(void *listener) {
  return UnregisterRaw(EventTypeID<E>(), listener);
}

template <typename E> MOSAIC_INLINE void Dispatch(const E &event) noexcept {
  DispatchRaw(EventTypeID<E>(), &event);
}

} // namespace mosaic::events
