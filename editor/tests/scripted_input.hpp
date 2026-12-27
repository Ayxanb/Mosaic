#pragma once

#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/platform/input.hpp>

namespace mosaic::editor::test {

/// Motion of a locked pointer in the next frame. It reaches the program through mosaic::input and
/// never through ImGui, whose pointer rests meanwhile.
inline ImVec2 &LockedMotion() {
  static ImVec2 motion;
  return motion;
}

/// Keeps the desktop out of a scripted run: from now on ImGui takes input only from inside Script()
/// and does not notice that another window has the focus. Call once, with the context current.
inline void ShieldInput() {
  // Focus events are queued even while others are not accepted.
  ImGuiContextHook hook;
  hook.Type = ImGuiContextHookType_NewFramePre;
  hook.Callback = [](ImGuiContext *context, ImGuiContextHook *) {
    ImVector<ImGuiInputEvent> &queue = context->InputEventsQueue;
    for (int i = queue.Size - 1; i >= 0; --i) {
      if (queue[i].Type == ImGuiInputEventType_Focus)
        queue.erase(&queue[i]);
    }
    platform::InputState &input = platform::g_platform_state.input;
    input.mouse_dx = LockedMotion().x;
    input.mouse_dy = LockedMotion().y;
    LockedMotion() = {};
  };
  ImGui::AddContextHook(ImGui::GetCurrentContext(), &hook);
  ImGui::GetIO().SetAppAcceptingEvents(false);
}

/// Runs a step of the script, which may add input events.
template <typename Step> void Script(Step &&step) {
  ImGuiIO &io = ImGui::GetIO();
  io.SetAppAcceptingEvents(true);
  step();
  io.SetAppAcceptingEvents(false);
}

} // namespace mosaic::editor::test
