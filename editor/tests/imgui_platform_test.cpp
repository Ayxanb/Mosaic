// The platform bridge without a window: input is fed the way the window backend feeds it, state
// first and event second.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <string>

#include <imgui.h>

#include <mosaic/platform/events.hpp>
#include <mosaic/platform/input.hpp>

#include "rhi_imgui/imgui_platform.hpp"

namespace {

using namespace mosaic;
using editor::ImGuiPlatform;

constexpr window::WindowHandle kWindow{1u};

struct Ui {
  Ui() {
    REQUIRE(events::Initialize());
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    // Lets NewFrame run without a renderer; no texture is ever uploaded.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    auto created = ImGuiPlatform::Create(kWindow);
    REQUIRE(created.has_value());
    platform = std::move(*created);
  }

  ~Ui() {
    platform.Destroy();
    ImGui::DestroyContext();
    input::internal::ResetState();
    input::Update();
    input::ClearTextInput();
    events::Shutdown();
  }

  template <typename Draw> void Frame(Draw &&draw) {
    platform.NewFrame(800u, 600u, 1.0f / 60.0f);
    ImGui::NewFrame();
    draw();
    ImGui::Render();
    platform.EndFrame();
    input::Update();
  }
  void Frame() {
    Frame([] {});
  }

  static void Key(input::Keys key, bool down) {
    input::internal::ProcessKey(key, down);
    if (key == input::Keys::LControl)
      input::internal::ProcessKey(input::Keys::Control, down);
    if (down)
      events::Dispatch(events::KeyPressed{key});
    else
      events::Dispatch(events::KeyReleased{key});
  }

  static void Button(input::Buttons button, bool down) {
    input::internal::ProcessButton(button, down);
    if (down)
      events::Dispatch(events::MouseButtonPressed{button});
    else
      events::Dispatch(events::MouseButtonReleased{button});
  }

  static void Move(i32 x, i32 y) {
    input::internal::ProcessMouseMove(x, y);
    events::Dispatch(events::MouseMoved{x, y});
  }

  ImGuiPlatform platform;
};

} // namespace

TEST_CASE("creation needs a window and a context without a platform backend") {
  Ui ui;
  CHECK_FALSE(ImGuiPlatform::Create(window::WindowHandle{}).has_value());
  CHECK_FALSE(ImGuiPlatform::Create(kWindow).has_value());
  ui.platform.Destroy();
  CHECK(ImGui::GetIO().BackendPlatformUserData == nullptr);
  CHECK(ImGuiPlatform::Create(kWindow).has_value());
}

TEST_CASE("the frame takes its size in pixels without a framebuffer scale") {
  Ui ui;
  ui.Frame();
  CHECK(ImGui::GetIO().DisplaySize.x == 800.0f);
  CHECK(ImGui::GetIO().DisplaySize.y == 600.0f);
  CHECK(ImGui::GetIO().DisplayFramebufferScale.x == 1.0f);
}

TEST_CASE("keys arrive with their modifiers") {
  Ui ui;
  ui.Key(input::Keys::LControl, true);
  ui.Key(input::Keys::Z, true);
  ui.Frame([] {
    CHECK(ImGui::IsKeyDown(ImGuiKey_LeftCtrl));
    CHECK(ImGui::IsKeyDown(ImGuiKey_Z));
    CHECK(ImGui::GetIO().KeyCtrl);
    CHECK_FALSE(ImGui::GetIO().KeyShift);
  });
  ui.Key(input::Keys::Z, false);
  ui.Key(input::Keys::LControl, false);
  ui.Frame();
  ui.Frame([] {
    CHECK_FALSE(ImGui::IsKeyDown(ImGuiKey_Z));
    CHECK_FALSE(ImGui::GetIO().KeyCtrl);
  });
}

TEST_CASE("a click shorter than a frame is not lost") {
  Ui ui;
  ui.Move(40, 50);
  ui.Frame();
  ui.Button(input::Buttons::Right, true);
  ui.Button(input::Buttons::Right, false);
  ui.Frame([] {
    CHECK(ImGui::IsMouseClicked(ImGuiMouseButton_Right));
    CHECK(ImGui::GetIO().MousePos.x == 40.0f);
    CHECK(ImGui::GetIO().MousePos.y == 50.0f);
  });
  ui.Frame([] { CHECK_FALSE(ImGui::IsMouseDown(ImGuiMouseButton_Right)); });
}

TEST_CASE("a position set without an event replaces the one of the last event") {
  Ui ui;
  ui.Move(40, 50);
  input::internal::ProcessMouseMove(-1, -1); // what a host with fixed frame time does
  ui.Frame([] {
    CHECK(ImGui::GetIO().MousePos.x == -1.0f);
    CHECK(ImGui::GetIO().MousePos.y == -1.0f);
  });
}

TEST_CASE("nothing is hovered once the pointer has left, except during a drag") {
  Ui ui;
  ui.Move(40, 50);
  ui.Frame([] { CHECK(ImGui::IsMousePosValid()); });
  events::Dispatch(events::MouseLeft{kWindow.index + 1u});
  ui.Frame([] { CHECK(ImGui::IsMousePosValid()); });
  events::Dispatch(events::MouseLeft{kWindow.index});
  ui.Frame([] { CHECK_FALSE(ImGui::IsMousePosValid()); });
  ui.Frame([] { CHECK_FALSE(ImGui::IsMousePosValid()); });
  ui.Move(41, 50);
  ui.Button(input::Buttons::Left, true);
  ui.Frame([] { CHECK(ImGui::GetIO().MousePos.x == 41.0f); });
  events::Dispatch(events::MouseLeft{kWindow.index});
  ui.Frame([] { CHECK(ImGui::GetIO().MousePos.x == 41.0f); });
}

TEST_CASE("a locked pointer rests, also for a click right after it was freed") {
  Ui ui;
  ui.Move(40, 50);
  ui.Frame();
  input::SetCursorLocked(true);
  ui.Move(340, 250); // the SDK goes on counting from where the pointer was
  ui.Frame([] { CHECK(ImGui::GetIO().MousePos.x == 40.0f); });
  input::SetCursorLocked(false);
  ui.Frame([] { CHECK(ImGui::GetIO().MousePos.x == 40.0f); });
  ui.Button(input::Buttons::Left, true);
  ui.Frame([] {
    CHECK(ImGui::GetIO().MouseDown[0]);
    CHECK(ImGui::GetIO().MousePos.x == 40.0f);
    CHECK(ImGui::GetIO().MousePos.y == 50.0f);
  });
  ui.Button(input::Buttons::Left, false);
  ui.Frame();
  ui.Move(41, 50);
  ui.Frame([] { CHECK(ImGui::GetIO().MousePos.x == 41.0f); });
}

TEST_CASE("losing the focus releases held keys and buttons") {
  Ui ui;
  ui.Move(10, 10);
  ui.Key(input::Keys::W, true);
  ui.Button(input::Buttons::Left, true);
  ui.Frame();
  ui.Frame();

  events::Dispatch(events::WindowFocusLost{kWindow.index + 1u});
  ui.Frame([] { CHECK(ImGui::IsKeyDown(ImGuiKey_W)); });

  input::internal::ResetState(); // as the window backend does before the event
  events::Dispatch(events::WindowFocusLost{kWindow.index});
  ui.Frame();
  ui.Frame([] {
    CHECK_FALSE(ImGui::IsKeyDown(ImGuiKey_W));
    CHECK_FALSE(ImGui::IsMouseDown(ImGuiMouseButton_Left));
  });
}

TEST_CASE("the wheel scrolls in both axes by notches") {
  Ui ui;
  input::internal::ProcessMouseWheel(240);
  input::internal::ProcessMouseHWheel(120); // to the right, which ImGui counts as negative
  ui.Frame([] {
    CHECK(ImGui::GetIO().MouseWheel == 2.0f);
    CHECK(ImGui::GetIO().MouseWheelH == -1.0f);
  });
  ui.Frame([] { CHECK(ImGui::GetIO().MouseWheel == 0.0f); });
}

TEST_CASE("text beyond the basic plane arrives whole and is consumed") {
  Ui ui;
  input::internal::ProcessTextInput(0x1F600u);
  ui.Frame([] {
    const ImVector<ImWchar> &characters = ImGui::GetIO().InputQueueCharacters;
    REQUIRE(characters.Size == 1);
    CHECK(characters[0] == 0x1F600u);
  });
  CHECK(input::DrainTextInput().empty());
}

TEST_CASE("text typed before Enter reaches the field before it is submitted") {
  Ui ui;
  std::array<char, 16> text{};
  std::string submitted;
  const auto draw = [&] {
    ImGui::Begin("window");
    if (!ImGui::IsAnyItemActive())
      ImGui::SetKeyboardFocusHere();
    if (ImGui::InputText("field", text.data(), text.size(), ImGuiInputTextFlags_EnterReturnsTrue))
      submitted = text.data();
    ImGui::End();
  };
  ui.Frame(draw);
  ui.Frame(draw);
  ui.Frame(draw);

  // One poll holds both: the characters queue apart from the key events.
  input::internal::ProcessTextInput('o');
  input::internal::ProcessTextInput('k');
  ui.Key(input::Keys::Enter, true);
  ui.Key(input::Keys::Enter, false);
  for (int i = 0; i < 4 && submitted.empty(); ++i)
    ui.Frame(draw);
  CHECK(submitted == "ok");
}

TEST_CASE("the UI captures input over its windows unless a viewport lets it through") {
  Ui ui;
  const auto draw = [] {
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(200.0f, 200.0f));
    ImGui::Begin("window");
    ImGui::End();
  };
  ui.Move(100, 100);
  ui.Frame(draw);
  ui.Frame(draw);
  CHECK(input::IsMouseCaptured());

  ui.Frame([&] {
    draw();
    ui.platform.AllowInputThrough(true, false);
  });
  CHECK_FALSE(input::IsMouseCaptured());
  ui.Frame(draw);
  CHECK(input::IsMouseCaptured());

  ui.Move(600, 500);
  ui.Frame(draw);
  ui.Frame(draw);
  CHECK_FALSE(input::IsMouseCaptured());
}
