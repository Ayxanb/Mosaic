#include "rhi_imgui/imgui_platform.hpp"

#include <algorithm>
#include <cfloat>
#include <string>
#include <utility>

#include <imgui.h>

#include <mosaic/platform/events.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/platform.hpp>

namespace mosaic::editor {

namespace {

// One wheel notch in the SDK's units.
constexpr f32 kWheelNotch = 120.0f;

[[nodiscard]] ImGuiKey ToImGuiKey(input::Keys key) noexcept {
  using input::Keys;
  // These ranges are contiguous in both enumerations.
  const auto offset = [key](Keys first, Keys last, ImGuiKey mapped) {
    return key >= first && key <= last
               ? static_cast<ImGuiKey>(mapped + (static_cast<int>(key) - static_cast<int>(first)))
               : ImGuiKey_None;
  };
  if (const ImGuiKey mapped = offset(Keys::A, Keys::Z, ImGuiKey_A))
    return mapped;
  if (const ImGuiKey mapped = offset(Keys::Num0, Keys::Num9, ImGuiKey_0))
    return mapped;
  if (const ImGuiKey mapped = offset(Keys::F1, Keys::F24, ImGuiKey_F1))
    return mapped;
  if (const ImGuiKey mapped = offset(Keys::Numpad0, Keys::Numpad9, ImGuiKey_Keypad0))
    return mapped;

  switch (key) {
  case Keys::Escape:
    return ImGuiKey_Escape;
  case Keys::Tab:
    return ImGuiKey_Tab;
  case Keys::CapsLock:
    return ImGuiKey_CapsLock;
  case Keys::Enter:
    return ImGuiKey_Enter;
  case Keys::Space:
    return ImGuiKey_Space;
  case Keys::Backspace:
    return ImGuiKey_Backspace;
  case Keys::LShift:
    return ImGuiKey_LeftShift;
  case Keys::RShift:
    return ImGuiKey_RightShift;
  case Keys::LControl:
    return ImGuiKey_LeftCtrl;
  case Keys::RControl:
    return ImGuiKey_RightCtrl;
  case Keys::LAlt:
    return ImGuiKey_LeftAlt;
  case Keys::RAlt:
    return ImGuiKey_RightAlt;
  case Keys::LWin:
    return ImGuiKey_LeftSuper;
  case Keys::RWin:
    return ImGuiKey_RightSuper;
  case Keys::Apps:
    return ImGuiKey_Menu;
  case Keys::Insert:
    return ImGuiKey_Insert;
  case Keys::Delete:
    return ImGuiKey_Delete;
  case Keys::Home:
    return ImGuiKey_Home;
  case Keys::End:
    return ImGuiKey_End;
  case Keys::PageUp:
    return ImGuiKey_PageUp;
  case Keys::PageDown:
    return ImGuiKey_PageDown;
  case Keys::Left:
    return ImGuiKey_LeftArrow;
  case Keys::Up:
    return ImGuiKey_UpArrow;
  case Keys::Right:
    return ImGuiKey_RightArrow;
  case Keys::Down:
    return ImGuiKey_DownArrow;
  case Keys::NumLock:
    return ImGuiKey_NumLock;
  case Keys::ScrollLock:
    return ImGuiKey_ScrollLock;
  case Keys::PrintScreen:
    return ImGuiKey_PrintScreen;
  case Keys::Pause:
    return ImGuiKey_Pause;
  case Keys::NumpadMultiply:
    return ImGuiKey_KeypadMultiply;
  case Keys::NumpadAdd:
    return ImGuiKey_KeypadAdd;
  case Keys::NumpadSubtract:
    return ImGuiKey_KeypadSubtract;
  case Keys::NumpadDecimal:
    return ImGuiKey_KeypadDecimal;
  case Keys::NumpadDivide:
    return ImGuiKey_KeypadDivide;
  case Keys::Semicolon:
    return ImGuiKey_Semicolon;
  case Keys::Equals:
    return ImGuiKey_Equal;
  case Keys::Comma:
    return ImGuiKey_Comma;
  case Keys::Minus:
    return ImGuiKey_Minus;
  case Keys::Period:
    return ImGuiKey_Period;
  case Keys::Slash:
    return ImGuiKey_Slash;
  case Keys::Grave:
    return ImGuiKey_GraveAccent;
  case Keys::LBracket:
    return ImGuiKey_LeftBracket;
  case Keys::Backslash:
    return ImGuiKey_Backslash;
  case Keys::RBracket:
    return ImGuiKey_RightBracket;
  case Keys::Apostrophe:
    return ImGuiKey_Apostrophe;
  default:
    return ImGuiKey_None;
  }
}

[[nodiscard]] input::CursorShape ToCursorShape(ImGuiMouseCursor cursor) noexcept {
  switch (cursor) {
  case ImGuiMouseCursor_TextInput:
    return input::CursorShape::IBeam;
  case ImGuiMouseCursor_ResizeAll:
    return input::CursorShape::ResizeAll;
  case ImGuiMouseCursor_ResizeNS:
    return input::CursorShape::ResizeNS;
  case ImGuiMouseCursor_ResizeEW:
    return input::CursorShape::ResizeEW;
  case ImGuiMouseCursor_ResizeNESW:
    return input::CursorShape::ResizeNESW;
  case ImGuiMouseCursor_ResizeNWSE:
    return input::CursorShape::ResizeNWSE;
  case ImGuiMouseCursor_Hand:
    return input::CursorShape::Hand;
  case ImGuiMouseCursor_NotAllowed:
    return input::CursorShape::NotAllowed;
  default:
    return input::CursorShape::Arrow;
  }
}

} // namespace

struct ImGuiPlatform::Impl {
  ImGuiIO *io = nullptr;
  ImGuiPlatformIO *platform_io = nullptr;
  std::string clipboard; // what the last Platform_GetClipboardTextFn returned
  i32 mouse_x = 0;       // the position last seen
  i32 mouse_y = 0;
  window::WindowHandle window{};
  bool virtual_position = false; // it was counted while the cursor was locked
  bool cursor_hidden = false;
  bool allow_mouse = false;
  bool allow_keyboard = false;

  // The SDK queues text apart from its events. Draining it before every key and button keeps the
  // order in which both arrived.
  void FlushText() {
    for (const u32 codepoint : input::DrainTextInput())
      io->AddInputCharacter(codepoint);
    input::ClearTextInput();
  }

  // With a locked cursor the position is a virtual one, so ImGui keeps the last real one. The SDK
  // goes on reporting the virtual one after that, until the mouse moves.
  void AddMousePosition(i32 x, i32 y) {
    const bool stale = virtual_position && x == mouse_x && y == mouse_y;
    mouse_x = x;
    mouse_y = y;
    virtual_position = stale || input::IsCursorLocked();
    if (!virtual_position)
      io->AddMousePosEvent(static_cast<f32>(x), static_cast<f32>(y));
  }

  void AddKey(input::Keys key, bool down) {
    FlushText();
    io->AddKeyEvent(ImGuiMod_Ctrl, input::IsKeyHeldRaw(input::Keys::Control));
    io->AddKeyEvent(ImGuiMod_Shift, input::IsKeyHeldRaw(input::Keys::Shift));
    io->AddKeyEvent(ImGuiMod_Alt, input::IsKeyHeldRaw(input::Keys::Alt));
    io->AddKeyEvent(ImGuiMod_Super, input::IsKeyHeldRaw(input::Keys::LWin) ||
                                        input::IsKeyHeldRaw(input::Keys::RWin));
    if (const ImGuiKey mapped = ToImGuiKey(key); mapped != ImGuiKey_None)
      io->AddKeyEvent(mapped, down);
  }

  void AddButton(input::Buttons button, bool down) {
    FlushText();
    // A click that gives the window focus may come without a motion event.
    const platform::InputState &state = platform::g_platform_state.input;
    AddMousePosition(state.mouse_x, state.mouse_y);
    // input::Buttons and ImGui number the five buttons alike.
    io->AddMouseButtonEvent(static_cast<int>(button), down);
  }
};

ImGuiPlatform::ImGuiPlatform() noexcept = default;
ImGuiPlatform::ImGuiPlatform(ImGuiPlatform &&) noexcept = default;

ImGuiPlatform &ImGuiPlatform::operator=(ImGuiPlatform &&other) noexcept {
  if (this != &other) {
    Destroy();
    impl_ = std::move(other.impl_);
  }
  return *this;
}

ImGuiPlatform::~ImGuiPlatform() { Destroy(); }

Result<ImGuiPlatform> ImGuiPlatform::Create(window::WindowHandle window) {
  if (ImGui::GetCurrentContext() == nullptr)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "No current ImGui context"});
  if (!window.IsValid())
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Invalid window handle"});
  ImGuiIO &io = ImGui::GetIO();
  if (io.BackendPlatformUserData != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "The ImGui context already has a platform backend"});
  }

  ImGuiPlatform result;
  result.impl_ = std::make_unique<Impl>();
  Impl *impl = result.impl_.get();
  impl->io = &io;
  impl->platform_io = &ImGui::GetPlatformIO();
  impl->mouse_x = platform::g_platform_state.input.mouse_x;
  impl->mouse_y = platform::g_platform_state.input.mouse_y;

  io.BackendPlatformName = "mosaic_window";
  io.BackendPlatformUserData = impl;
  io.BackendFlags |= ImGuiBackendFlags_HasMouseCursors;
  impl->window = window;
  impl->platform_io->Platform_ImeUserData = impl;
  impl->platform_io->Platform_SetImeDataFn = [](ImGuiContext *, ImGuiViewport *,
                                                ImGuiPlatformImeData *data) {
    const auto *self = static_cast<const Impl *>(ImGui::GetPlatformIO().Platform_ImeUserData);
    if (data->WantVisible) {
      (void)window::SetTextInputArea(self->window, static_cast<i32>(data->InputPos.x),
                                     static_cast<i32>(data->InputPos.y), 1u,
                                     static_cast<u32>(std::max(data->InputLineHeight, 1.0f)));
    }
  };
  impl->platform_io->Platform_ClipboardUserData = impl;
  impl->platform_io->Platform_GetClipboardTextFn = [](ImGuiContext *) -> const char * {
    Impl *self = static_cast<Impl *>(ImGui::GetPlatformIO().Platform_ClipboardUserData);
    self->clipboard = input::GetClipboardText();
    return self->clipboard.c_str();
  };
  impl->platform_io->Platform_SetClipboardTextFn = [](ImGuiContext *, const char *text) {
    input::SetClipboardText(text);
  };

  input::ClearTextInput();
  events::Register<events::KeyPressed>(impl, [impl](const events::KeyPressed &event) {
    impl->AddKey(event.key, true);
    return false;
  });
  events::Register<events::KeyReleased>(impl, [impl](const events::KeyReleased &event) {
    impl->AddKey(event.key, false);
    return false;
  });
  events::Register<events::MouseButtonPressed>(impl,
                                               [impl](const events::MouseButtonPressed &event) {
                                                 impl->AddButton(event.button, true);
                                                 return false;
                                               });
  events::Register<events::MouseButtonReleased>(impl,
                                                [impl](const events::MouseButtonReleased &event) {
                                                  impl->AddButton(event.button, false);
                                                  return false;
                                                });
  events::Register<events::MouseMoved>(impl, [impl](const events::MouseMoved &event) {
    impl->AddMousePosition(event.x, event.y);
    return false;
  });
  const u32 window_id = window.index;
  // While a button is held the window keeps getting the position, so a drag goes on outside.
  events::Register<events::MouseLeft>(impl, [impl, window_id](const events::MouseLeft &event) {
    if (event.window_id == window_id && !ImGui::IsAnyMouseDown())
      impl->io->AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    return false;
  });
  events::Register<events::WindowFocusGained>(
      impl, [impl, window_id](const events::WindowFocusGained &event) {
        if (event.window_id == window_id)
          impl->io->AddFocusEvent(true);
        return false;
      });
  // ImGui releases every held key and button when it loses focus.
  events::Register<events::WindowFocusLost>(
      impl, [impl, window_id](const events::WindowFocusLost &event) {
        if (event.window_id == window_id) {
          impl->FlushText();
          impl->io->AddFocusEvent(false);
        }
        return false;
      });
  return result;
}

void ImGuiPlatform::Destroy() noexcept {
  if (!impl_)
    return;
  events::UnregisterAll(impl_.get());
  ImGuiIO &io = *impl_->io;
  io.BackendPlatformName = nullptr;
  io.BackendPlatformUserData = nullptr;
  io.BackendFlags &= ~ImGuiBackendFlags_HasMouseCursors;
  impl_->platform_io->ClearPlatformHandlers();
  input::SetCaptureMouse(false);
  input::SetCaptureKeyboard(false);
  if (impl_->cursor_hidden)
    input::SetCursorVisible(true);
  input::SetCursorShape(input::CursorShape::Arrow);
  impl_.reset();
}

void ImGuiPlatform::NewFrame(u32 width, u32 height, f32 delta_seconds) {
  if (!impl_)
    return;
  ImGuiIO &io = *impl_->io;
  io.DisplaySize = ImVec2(static_cast<f32>(width), static_cast<f32>(height));
  io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
  io.DeltaTime = delta_seconds > 0.0f ? delta_seconds : 1.0f / 60.0f;
  impl_->FlushText();
  const platform::InputState &state = platform::g_platform_state.input;
  // The polled position can change without an event: a host with fixed frame time moves it off
  // every widget, so that captures do not depend on where the pointer rests.
  if (state.mouse_x != impl_->mouse_x || state.mouse_y != impl_->mouse_y)
    impl_->AddMousePosition(state.mouse_x, state.mouse_y);
  // The accessors of mosaic::input report no wheel while the UI has captured the mouse. ImGui's
  // horizontal axis grows to the left.
  if (state.wheel_delta != 0 || state.hwheel_delta != 0) {
    io.AddMouseWheelEvent(static_cast<f32>(-state.hwheel_delta) / kWheelNotch,
                          static_cast<f32>(state.wheel_delta) / kWheelNotch);
  }
}

void ImGuiPlatform::EndFrame() {
  if (!impl_)
    return;
  const ImGuiIO &io = *impl_->io;
  input::SetCaptureMouse(io.WantCaptureMouse && !impl_->allow_mouse);
  input::SetCaptureKeyboard(io.WantCaptureKeyboard && !impl_->allow_keyboard);
  impl_->allow_mouse = false;
  impl_->allow_keyboard = false;

  if ((io.ConfigFlags & ImGuiConfigFlags_NoMouseCursorChange) != 0 || input::IsCursorLocked())
    return;
  const ImGuiMouseCursor cursor = ImGui::GetMouseCursor();
  const bool hidden = io.MouseDrawCursor || cursor == ImGuiMouseCursor_None;
  // Only a change is applied, so that another owner of the visibility is not overridden.
  if (hidden != impl_->cursor_hidden) {
    input::SetCursorVisible(!hidden);
    impl_->cursor_hidden = hidden;
  }
  if (!hidden)
    input::SetCursorShape(ToCursorShape(cursor));
}

void ImGuiPlatform::AllowInputThrough(bool mouse, bool keyboard) noexcept {
  if (!impl_)
    return;
  impl_->allow_mouse = impl_->allow_mouse || mouse;
  impl_->allow_keyboard = impl_->allow_keyboard || keyboard;
}

} // namespace mosaic::editor
