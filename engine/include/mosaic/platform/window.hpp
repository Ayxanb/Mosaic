#pragma once

#include <functional>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>

namespace mosaic {
using HookId = u32;
}

namespace mosaic::window {

using WindowHandle = Handle<struct WindowTag>;

enum class Flags : u8 {
  None = 0,
  Resizable = 1 << 0,
  Fullscreen = 1 << 1,
  Borderless = 1 << 2,
  Hidden = 1 << 3,
  Maximized = 1 << 4,
  Minimized = 1 << 5,
  /// The window system blends the window with what is behind it by the alpha of its pixels. See
  /// IsTransparent.
  Transparent = 1 << 6,
  Default = Resizable,
};
MOSAIC_ENUM_CLASS_BITWISE_OPERATORS(Flags)

/// width and height are requested in physical pixels; a windowed window is clamped to the primary
/// display's usable area. A negative x or y centres.
struct Desc {
  std::string title;
  u32 width;
  u32 height;
  Flags flags = Flags::Default;
  i32 x = -1; // -1 = centered
  i32 y = -1;
};

/// Returns an invalid handle on failure, and always in builds without graphics. The first window is
/// the primary one. Closing it requests dispatch events::Quit; closing a secondary one only
/// WindowClosed. All window functions are main-thread only.
MOSAIC_PLATFORM_API WindowHandle Open(const Desc &desc);
/// Destroys the window. If it was primary the oldest remaining window takes over; closing the last
/// one shuts down video and gamepads and drops all hooks. Dispatches no event.
MOSAIC_PLATFORM_API void Close(WindowHandle);
MOSAIC_PLATFORM_API bool IsAlive(WindowHandle);

/// The SDL_Window of a window, not the handle that the operating system knows it by; null for a
/// dead handle.
MOSAIC_PLATFORM_API void *GetNativeHandle(WindowHandle);
/// True when the window was opened with Flags::Transparent and the window system accepted it. What
/// is behind the window shows only if its swapchain also keeps alpha (rhi::CompositeAlpha), and
/// neither fact proves that the driver blends.
MOSAIC_PLATFORM_API bool IsTransparent(WindowHandle);
/// Factor from design units to pixels on the window's display: 1.5 at 150 %, and 1 for a dead
/// handle. It changes when the window moves to another display, so read it every frame.
MOSAIC_PLATFORM_API f32 GetContentScale(WindowHandle);
/// Sizes are in pixels; all queries return 0 or false for a dead handle.
MOSAIC_PLATFORM_API u32 GetWidth(WindowHandle);
MOSAIC_PLATFORM_API u32 GetHeight(WindowHandle);
MOSAIC_PLATFORM_API bool IsFocused(WindowHandle);
MOSAIC_PLATFORM_API bool IsMinimized(WindowHandle);
MOSAIC_PLATFORM_API bool IsFullscreen(WindowHandle);

MOSAIC_PLATFORM_API void GetSize(WindowHandle, u32 *w, u32 *h);
MOSAIC_PLATFORM_API void GetPosition(WindowHandle, i32 *x, i32 *y);

MOSAIC_PLATFORM_API void SetTitle(WindowHandle, std::string_view title);
MOSAIC_PLATFORM_API void SetSize(WindowHandle, u32 width, u32 height);
MOSAIC_PLATFORM_API void SetPosition(WindowHandle, i32 x, i32 y);

/// Invalid while no window is open.
MOSAIC_PLATFORM_API WindowHandle GetPrimary();
MOSAIC_PLATFORM_API WindowHandle GetFocused();

/// Pumps events for all windows; call once per frame.
MOSAIC_PLATFORM_API void PollEvents();

/// Intercepts events before the engine handles them, in registration order. The SDL3 backend passes
/// a pointer to the SDL_Event as `native_window`, its type as `msg`, and zero for the other
/// arguments. Returning true consumes the event.
using MessageHookFn = bool (*)(void *native_window, u32 msg, u64 wparam, i64 lparam);
/// Returns 0 for a null hook or without graphics.
MOSAIC_PLATFORM_API HookId AddMessageHook(MessageHookFn fn);
MOSAIC_PLATFORM_API void RemoveMessageHook(HookId id);

/// Material that the window system draws behind the transparent pixels of a window.
enum class BackdropEffect : u8 {
  None,
  Mica,    ///< The desktop wallpaper, tinted.
  Acrylic, ///< What is behind the window, blurred. A plain color while the window is unfocused.
};

/// Sets the material behind a window, which should be Flags::Transparent, in a dark or light tint.
/// Returns false when the system does not offer it, which includes every system but Windows 11
/// 22H2 and later; the window is then unchanged. BackdropEffect::None always succeeds on a live
/// window. While the user has transparency effects turned off, Windows shows a plain color instead,
/// which is not reported.
MOSAIC_PLATFORM_API bool SetBackdropEffect(WindowHandle, BackdropEffect effect, bool dark);

/// What a point of a window does under the mouse.
enum class HitTest : u8 {
  Client,  ///< Ordinary content; the application gets the mouse events.
  Caption, ///< Drags the window, and maximizes or restores it on a double click.
  Left,
  Right,
  Top,
  Bottom,
  TopLeft,
  TopRight,
  BottomLeft,
  BottomRight, ///< This and the seven before it resize the window from that edge or corner.
};

/// Classifies a point in pixels from the window's top left corner.
using HitTestFn = std::function<HitTest(i32 x, i32 y)>;
/// Gives a window its own title bar and resize borders. Meant for Flags::Borderless, because fn
/// also decides for a system title bar, whose buttons would stop working. fn runs on the main
/// thread inside PollEvents, whenever the window system asks, and must not open or close windows.
/// The application gets no mouse events for a point that is not HitTest::Client. An empty fn
/// restores the default. Returns false for a dead handle or when the system has no hit-testing.
MOSAIC_PLATFORM_API bool SetHitTestCallback(WindowHandle, HitTestFn fn);

/// Turns text input on or off, and the system's input method or on-screen keyboard with it. It is
/// on when a window opens; without it input::GetTextInput gets no characters. Returns false for a
/// dead handle or without graphics.
MOSAIC_PLATFORM_API bool SetTextInput(WindowHandle, bool on);
/// Tells the input method where text is being typed, in pixels from the window's top left corner,
/// so that its candidates show beside it. Returns false as SetTextInput does.
MOSAIC_PLATFORM_API bool SetTextInputArea(WindowHandle, i32 x, i32 y, u32 width, u32 height);

/// Queues the same close request the title bar would, handled by the next PollEvents.
MOSAIC_PLATFORM_API void RequestClose(WindowHandle h);
/// Switches between borderless fullscreen on the window's display and its earlier size and place.
/// IsFullscreen and the size follow in a later PollEvents. Returns false for a dead handle or if
/// the window system refuses.
MOSAIC_PLATFORM_API bool SetFullscreen(WindowHandle h, bool on);
MOSAIC_PLATFORM_API void Minimize(WindowHandle h);
MOSAIC_PLATFORM_API void Maximize(WindowHandle h);
MOSAIC_PLATFORM_API void Restore(WindowHandle h);
MOSAIC_PLATFORM_API bool IsMaximized(WindowHandle h);

/// Shows an error in a dialog of the system and returns when the user has closed it. For an error
/// that ends the program; no window has to be open. Returns false when there is no dialog to show,
/// which includes builds without graphics.
MOSAIC_PLATFORM_API bool ShowError(std::string_view title, std::string_view message);

} // namespace mosaic::window
