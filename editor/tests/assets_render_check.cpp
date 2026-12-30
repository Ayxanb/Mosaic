// A program to look at, not a CTest test: the editor with the asset browser on a project that it
// writes itself. Takes the options of mosaic_editor. The environment variable ASSETS_CHECK_SCENE
// drives it into one state:
//   tree      the tree with open folders and a selection (the default)
//   grid      thumbnails of a folder          search     a search and a filter
//   texture, channel, pixels, mesh, patched, json, sound, shader, other
//             the preview of such a file; "channel" shows alpha, "pixels" the picture at 1:1
//   close     a mesh opened and closed with Escape in every 40 frames, printing how often
//   broken    a shader that stops compiling, with its notice
//   empty     no project                      ask        the question about unsaved changes
//   drop      files dragged onto fields of the inspector, printing what they did
//   live      times from saving a shader to its new picture, and other changes on disk
//   big       10,000 files: scrolling, a search, both layouts, printing the CPU time

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/asset_guid.hpp>

#include "host/editor_host.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_assets/assets_module.hpp"
#include "modules/editor_core/asset_preview.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/file_actions.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_inspector/inspector_module.hpp"
#include "modules/editor_outliner/outliner_module.hpp"
#include "scripted_input.hpp"

namespace check {

struct Sign {
  mosaic::assets::AssetRef texture_path{};
  mosaic::assets::AssetRef model_path{};
};

} // namespace check

MOSAIC_REFLECT_BEGIN(::check::Sign)
MOSAIC_REFLECT_FIELD(texture_path)
MOSAIC_REFLECT_FIELD(model_path)
MOSAIC_REFLECT_END()

namespace {

using namespace mosaic;
using namespace mosaic::editor;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

[[nodiscard]] std::string SceneName() {
  const char *chosen = std::getenv("ASSETS_CHECK_SCENE");
  return chosen != nullptr ? chosen : "tree";
}

// One for each scene, so that several can run side by side.
[[nodiscard]] fs::path ProjectDirectory(const std::string &scene) {
  return fs::path(EDITOR_CHECK_DIR) / scene / "harbor";
}

[[nodiscard]] f64 Milliseconds(Clock::duration time) {
  return std::chrono::duration<f64, std::milli>(time).count();
}

void Write(const fs::path &file, std::string_view bytes) {
  std::error_code ignored;
  fs::create_directories(file.parent_path(), ignored);
  std::ofstream(file, std::ios::binary) << bytes;
}

void Put(std::string &out, u32 value, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    out += static_cast<char>((value >> (8 * i)) & 0xffu);
  }
}

// An uncompressed 32-bit TGA. `color` gives RGBA for a pixel.
template <typename Color> [[nodiscard]] std::string Tga(u32 width, u32 height, Color color) {
  std::string out("\0\0\2\0\0\0\0\0\0\0\0\0", 12u);
  Put(out, width, 2);
  Put(out, height, 2);
  out += static_cast<char>(32);
  out += static_cast<char>(0x28); // from the top, 8 bits of alpha
  for (u32 y = 0u; y < height; ++y) {
    for (u32 x = 0u; x < width; ++x) {
      const std::array<u32, 4> c = color(x, y);
      Put(out, c[2] | (c[1] << 8u) | (c[0] << 16u) | (c[3] << 24u), 4);
    }
  }
  return out;
}

[[nodiscard]] std::string Wav(u32 rate, f64 seconds) {
  const u32 frames = static_cast<u32>(rate * seconds);
  std::string out = "RIFF";
  Put(out, 36u + frames * 4u, 4);
  out += "WAVEfmt ";
  Put(out, 16u, 4);
  Put(out, 1u, 2);
  Put(out, 2u, 2);
  Put(out, rate, 4);
  Put(out, rate * 4u, 4);
  Put(out, 4u, 2);
  Put(out, 16u, 2);
  out += "data";
  Put(out, frames * 4u, 4);
  for (u32 i = 0u; i < frames; ++i) {
    Put(out, (i % 100u) * 200u, 2);
    Put(out, (i % 100u) * 200u, 2);
  }
  return out;
}

// A turned vase, so that the light and the outline tell whether the picture is right.
[[nodiscard]] std::string Obj() {
  constexpr u32 kSides = 40u;
  constexpr std::array<std::array<f32, 2>, 9> kProfile{{{0.0f, 0.0f},
                                                        {0.5f, 0.0f},
                                                        {0.75f, 0.4f},
                                                        {0.8f, 0.8f},
                                                        {0.55f, 1.3f},
                                                        {0.3f, 1.7f},
                                                        {0.32f, 1.9f},
                                                        {0.5f, 2.1f},
                                                        {0.44f, 2.1f}}};
  std::string out = "o vase\n";
  for (const auto &[radius, y] : kProfile) {
    for (u32 i = 0u; i < kSides; ++i) {
      const f32 angle = 6.2831853f * static_cast<f32>(i) / kSides;
      out += std::format("v {} {} {}\n", radius * std::cos(angle), y, radius * std::sin(angle));
    }
  }
  for (u32 ring = 0u; ring + 1u < kProfile.size(); ++ring) {
    for (u32 i = 0u; i < kSides; ++i) {
      const u32 a = ring * kSides + i + 1u, b = ring * kSides + (i + 1u) % kSides + 1u;
      out += std::format("f {} {} {} {}\n", a, a + kSides, b + kSides, b);
    }
  }
  return out;
}

constexpr std::string_view kShader = R"(#include "palette.slang"

struct VertexOut {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

[shader("vertex")]
VertexOut vertexMain(uint vertex_id : SV_VertexID) {
  const float2 uv = float2((vertex_id << 1u) & 2u, vertex_id & 2u);
  VertexOut output;
  output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
  output.uv = uv;
  return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target {
  const float wave = 0.5 + 0.5 * sin(22.0 * length(input.uv - 0.5));
  return float4(lerp(kDeep, kFoam, wave), 1.0);
}
)";

[[nodiscard]] std::string Palette(f32 red) {
  return std::format("static const float3 kDeep = float3({}, 0.18, 0.32);\n"
                     "static const float3 kFoam = float3(0.62, 0.86, 0.88);\n",
                     red);
}

[[nodiscard]] std::string Manifest(std::string_view id, std::string_view deps) {
  return std::format(R"({{"id":"{}","version":"1.0.0","deps":[{}]}})", id, deps);
}

void WriteProject(const fs::path &dir) {
  std::error_code ignored;
  fs::remove_all(dir, ignored);
  Write(dir / "pack.json", Manifest("harbor", ""));
  Write(dir / "scenes/port.scene.json", R"({"entities": []})");
  Write(dir / "scenes/lighthouse.scene.json", R"({"entities": []})");
  Write(dir / "prefabs/crane.prefab.json", R"({"entities": []})");
  Write(dir / "sounds/horn.wav", Wav(44100u, 2.5));
  Write(dir / "shaders/palette.slang", Palette(0.03f));
  Write(dir / "shaders/water.slang", kShader);
  Write(dir / "models/vase.obj", Obj());
  Write(dir / "notes.txt", "Notes");
  // Known values in quarters: gray 128, then red, green and blue of 200, 100 and 50.
  Write(dir / "textures/values.tga", Tga(64u, 64u, [](u32 x, u32 y) -> std::array<u32, 4> {
          if (y < 32u) {
            return x < 32u ? std::array<u32, 4>{128u, 128u, 128u, 255u}
                           : std::array<u32, 4>{200u, 0u, 0u, 255u};
          }
          return x < 32u ? std::array<u32, 4>{0u, 100u, 0u, 255u}
                         : std::array<u32, 4>{0u, 0u, 50u, 255u};
        }));
  Write(dir / "textures/leaf.tga", Tga(256u, 256u, [](u32 x, u32 y) -> std::array<u32, 4> {
          const f32 u = (static_cast<f32>(x) - 128.0f) / 128.0f;
          const f32 v = (static_cast<f32>(y) - 128.0f) / 128.0f;
          const f32 inside = 1.0f - (u * u * 2.2f + v * v);
          return {60u + x / 4u, 150u, 60u + y / 5u,
                  static_cast<u32>(std::clamp(inside * 4.0f, 0.0f, 1.0f) * 255.0f)};
        }));
  Write(dir / "textures/planks_with_a_long_name.tga",
        Tga(512u, 256u, [](u32 x, u32 y) -> std::array<u32, 4> {
          const u32 grain = (x * 7u + y * 3u) % 23u;
          return y % 64u < 3u ? std::array<u32, 4>{40u, 26u, 18u, 255u}
                              : std::array<u32, 4>{150u + grain, 105u + grain, 65u, 255u};
        }));
  Write(dir / "textures/broken.png", "not a picture");
  Write(dir / "tuning/crane.json",
        "{\n  \"name\": \"Harbor crane\",\n  \"reach_m\": 32,\n  \"speeds\": [1, 2, 4],\n"
        "  \"motor\": { \"power_kw\": 90, \"brake\": \"drum\" },\n  \"color\": \"yellow\"\n}\n");
  Write(dir / "mods/night/pack.json", Manifest("night_shift", R"("harbor")"));
  Write(dir / "mods/night/tuning/crane.json",
        R"({"reach_m": 40, "motor": {"brake": null, "lamp": "sodium"}})");
  Write(dir / "mods/night/textures/leaf.tga", Tga(64u, 64u, [](u32 x, u32 y) {
          return std::array<u32, 4>{30u, 40u + x, 90u + y, 255u};
        }));
  Write(dir / "mods/rust/pack.json", Manifest("rust", R"("night_shift")"));
  Write(dir / "mods/rust/tuning/crane.json", R"({"color": "rust", "speeds": [1, 2, 3, 5]})");
}

void WriteBigProject(const fs::path &dir) {
  std::error_code ignored;
  if (fs::exists(dir / "done", ignored)) {
    return;
  }
  Write(dir / "pack.json", Manifest("big", ""));
  constexpr std::array<const char *, 5> kNames{"rock.obj", "sand.png", "step.wav", "set.json",
                                               "tint.slang"};
  for (u32 i = 0u; i < 10000u; ++i) {
    Write(dir / std::format("area_{:02}/set_{:02}/{:05}_{}", i / 500u, i / 50u % 10u, i,
                            kNames[i % kNames.size()]),
          "");
  }
  Write(dir / "done", "");
}

struct Timing {
  f64 total = 0.0;
  f64 worst = 0.0;
  u32 frames = 0u;
  void Add(f64 ms) {
    total += ms;
    worst = std::max(worst, ms);
    ++frames;
  }
  void Print(const char *what) {
    if (frames > 0u) {
      std::printf("%s: %.3f ms on average, %.3f ms at most, over %u frames\n", what, total / frames,
                  worst, frames);
    }
    *this = {};
  }
};

struct Check {
  std::string scene = "tree";
  fs::path project{};
  App *app = nullptr;
  u32 frame = 0u;
  Timing panel{};
  Timing overlay{};
  EditId sign{};
  Clock::time_point saved{};
  u32 round = 0u;
  u32 listed = 0u; // the first frame with files
  Clock::time_point start = Clock::now();
  bool waiting = false;

  [[nodiscard]] f32 Scale() const { return ImGui::GetStyle().FontScaleMain; }
  void Mouse(ImVec2 at) const { ImGui::GetIO().AddMousePosEvent(at.x, at.y); }
  void Button(bool down) const { ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down); }
  void Key(ImGuiKey key, bool down) const { ImGui::GetIO().AddKeyEvent(key, down); }
  void Show(std::string_view path) const { app->Query<AssetPreview>()->Show(path); }

  [[nodiscard]] static ImGuiWindow *Find(std::string_view part) {
    for (ImGuiWindow *window : ImGui::GetCurrentContext()->Windows) {
      if (window->WasActive && std::string_view(window->Name).contains(part)) {
        return window;
      }
    }
    return nullptr;
  }
  [[nodiscard]] static ImGuiWindow *Window(std::string_view part) {
    if (ImGuiWindow *found = Find(part)) {
      return found;
    }
    std::printf("no window %.*s\n", static_cast<int>(part.size()), part.data());
    return ImGui::GetCurrentContext()->Windows[0];
  }
  // The middle of a line of the tree, counted from the top.
  [[nodiscard]] ImVec2 Line(int line, f32 x = 90.0f) const {
    const ImGuiWindow &files = *Window("##files");
    return {files.Pos.x + x * Scale(),
            files.Pos.y - files.Scroll.y + (static_cast<f32>(line) * 27.0f + 13.0f) * Scale()};
  }
  // A button of the row above the files, counted from the right.
  [[nodiscard]] ImVec2 Tool(int from_right) const {
    const ImGuiWindow &files = *Window("##files");
    return {files.Pos.x + files.Size.x - (15.0f + 32.0f * static_cast<f32>(from_right)) * Scale(),
            files.Pos.y - 20.0f * Scale()};
  }

  // One action every third frame, so that ImGui sees each event.
  struct Steps {
    const Check &check;
    u32 at;
    template <typename Action> void operator()(Action &&action) {
      if (check.frame == at) {
        action();
      }
      at += 3u;
    }
    template <typename Where> void Click(Where &&where) {
      (*this)([&] { check.Mouse(where()); });
      (*this)([&] { check.Button(true); });
      (*this)([&] { check.Button(false); });
    }
  };

  void OpenFolders(Steps &step) {
    // From below, so that the lines above stay where they are: 0 models, 1 prefabs, 2 scenes,
    // 3 shaders, 4 sounds, 5 textures, 6 tuning.
    for (const int line : {5, 3, 2}) {
      step.Click([this, line] { return Line(line, 8.0f); });
    }
  }

  void Drop() {
    Steps step{*this, 20u};
    step([&] {
      const EditContext ctx{*app->Query<SceneDocument>(), *app->Query<EntityDirectory>(),
                            *app->Query<SelectionService>(),
                            *app->Query<serialize::TypeRegistry>()};
      NewEntity entity{.name = "Sign"};
      entity.components.push_back({.name = "check.sign"});
      (void)app->Query<UndoStack>()->Execute(MakeCreateEntity(ctx, std::move(entity)));
      sign = app->Query<SelectionService>()->Primary();
    });
    step.Click([this] { return Line(5, 8.0f); });
    step.Click([this] { return Line(0, 8.0f); });
    // 0 models, 1 vase, 6 textures, 7 broken, 8 leaf, 9 planks, 10 values
    const auto drag = [&](int line, f32 field, const char *what) {
      step([&, line] {
        ImGui::SetScrollY(Window("##files"), static_cast<f32>(line - 1) * 27.0f * Scale());
      });
      step([] {});
      step([&, line] { Mouse(Line(line)); });
      step([&] { Button(true); });
      step([&, line] { Mouse({Line(line).x + 20.0f, Line(line).y}); });
      step([&, field] {
        const ImGuiWindow &inspector = *Window("###inspector");
        Mouse({inspector.Pos.x + 0.6f * inspector.Size.x, inspector.Pos.y + field * Scale()});
      });
      step([] {});
      step([&, what] {
        std::printf("%s: %s\n", what,
                    ImGui::GetMouseCursor() == ImGuiMouseCursor_NotAllowed ? "refused" : "taken");
      });
      step([&] { Button(false); });
      step([] {});
      step([&] {
        const auto &world = app->Query<SceneDocument>()->World();
        const check::Sign &now =
            world.Get<check::Sign>(app->Query<EntityDirectory>()->Resolve(sign));
        std::printf("  texture [%s] model [%s]\n", now.texture_path.path.c_str(),
                    now.model_path.path.c_str());
      });
    };
    drag(8, 335.0f, "a texture onto the texture field");
    drag(1, 335.0f, "a mesh onto the texture field");
    drag(1, 368.0f, "a mesh onto the model field");
  }

  // Saves a shader and watches for the notice that comes and goes with it.
  void Live() {
    const bool noticed = std::ranges::any_of(app->Query<Notifications>()->Active(),
                                             [](auto &n) { return n.key.starts_with("shader:"); });
    const bool breaks = round % 2u == 0u;
    if (waiting && noticed == breaks) {
      std::printf("%s shader shows after %.0f ms\n", breaks ? "the broken" : "the repaired",
                  Milliseconds(Clock::now() - saved));
      waiting = false;
      ++round;
    } else if (!waiting && frame >= 200u && frame % 40u == 0u && round < 6u) {
      saved = Clock::now();
      waiting = true;
      Write(project / "shaders/palette.slang", breaks ? "static const float3 kDeep = missing;\n"
                                                      : Palette(0.1f * static_cast<f32>(round)));
    }
  }

  void Big() {
    if (listed == 0u) {
      if (ImGuiWindow *files = Find("##files"); files == nullptr) {
        return;
      }
      listed = frame;
      std::printf("listed after %.0f ms\n", Milliseconds(Clock::now() - start));
      panel.Print("while the project is read, panel");
      overlay.Print("while the project is read, overlay");
    }
    const u32 since = frame - listed;
    Steps step{*this, listed + 1u};
    step([&] { Mouse({Window("##files")->Pos.x + 60.0f, Tool(0).y}); });
    step([&] { Button(true); });
    step([&] { Button(false); });
    step([&] { ImGui::GetIO().AddInputCharactersUTF8("0"); });
    step([] {});
    step([&] { panel.Print("typing a character that every path has, panel"); });
    step([&] { ImGui::GetIO().AddInputCharactersUTF8("x"); });
    step([] {});
    step([&] { panel.Print("typing one that few have, panel"); });
    step([&] { Key(ImGuiKey_Backspace, true); });
    step([&] { Key(ImGuiKey_Backspace, false); });
    if (since > 40u) {
      ImGui::SetScrollY(Window("##files"), static_cast<f32>((frame * 937u) % 200000u));
    }
    if (since == 40u) {
      panel.Print("searching 10,000 files, panel");
    }
    if (since == 140u) {
      panel.Print("every file open, scrolling, panel");
    }
    Steps grid{*this, listed + 141u};
    grid.Click([this] { return Tool(0); });
    if (since == 160u) {
      panel.Print("changing to the grid, panel");
    }
    if (since == 260u) {
      panel.Print("grid of every file, scrolling, panel");
      overlay.Print("since the files were listed, overlay");
      const auto before = Clock::now();
      (void)app->Query<CommandRegistry>()->Run(*app, "palette.open");
      std::printf("opening the palette: %.1f ms\n", Milliseconds(Clock::now() - before));
    }
  }

  // Runs after the panels of the frame.
  void Step() {
    if (frame == 0u) {
      test::ShieldInput();
    }
    if (scene == "broken" && frame == 60u) {
      Write(project / "shaders/palette.slang",
            Palette(0.03f) + "static const float kGlow = glow;\n");
    }
    if (scene == "live") {
      Live();
    }
    test::Script([this] {
      Steps step{*this, 20u};
      if (scene == "tree") {
        OpenFolders(step);
        step([this] { ImGui::SetScrollY(Window("##files"), 160.0f * Scale()); });
        step([] {});
        step.Click([this] { return Line(9); });
        step([this] { Mouse(Line(11)); });
      } else if (scene == "grid") {
        step.Click([this] { return Line(5); });
        step.Click([this] { return Tool(0); });
      } else if (scene == "search") {
        step.Click([this] { return ImVec2(Line(0).x, Tool(0).y); });
        step([] { ImGui::GetIO().AddInputCharactersUTF8("an"); });
        step([] {});
      } else if (scene == "drop") {
        Drop();
      } else if (scene == "big") {
        Big();
      } else if (scene == "ask") {
        step([this] {
          const EditContext ctx{*app->Query<SceneDocument>(), *app->Query<EntityDirectory>(),
                                *app->Query<SelectionService>(),
                                *app->Query<serialize::TypeRegistry>()};
          (void)app->Query<UndoStack>()->Execute(MakeCreateEntity(ctx, {.name = "Pier"}));
          app->Query<FileActions>()->OpenSceneAsset("scenes/port.scene.json");
        });
      }
      if (scene == "close" && frame >= 20u) {
        const u32 turn = (frame - 20u) % 40u;
        if (turn == 0u) {
          Show("models/vase.obj");
        } else if (turn == 30u || turn == 31u) {
          ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, turn == 30u);
        } else if (turn == 35u && app->Query<AssetPreview>()->Path().empty()) {
          std::printf("closed %u\n", (frame - 20u) / 40u + 1u);
        }
      }
      constexpr std::array<std::array<const char *, 2>, 11> kShown{
          {{"texture", "textures/leaf.tga"},
           {"channel", "textures/leaf.tga"},
           {"pixels", "textures/values.tga"},
           {"mesh", "models/vase.obj"},
           {"patched", "tuning/crane.json"},
           {"json", "scenes/port.scene.json"},
           {"sound", "sounds/horn.wav"},
           {"shader", "shaders/water.slang"},
           {"broken", "shaders/water.slang"},
           {"live", "shaders/water.slang"},
           {"other", "notes.txt"}}};
      for (const auto &[name, path] : kShown) {
        if (scene == name) {
          step([&] { Show(path); });
        }
      }
      const auto toolbar = [this](f32 x) {
        const ImGuiWindow &card = *Window("##card");
        return ImVec2(card.Pos.x + x * Scale(), card.Pos.y + 82.0f * Scale());
      };
      if (scene == "channel") {
        step([] {});
        step([] {});
        step([] {});
        step.Click([&] { return toolbar(212.0f); });
      }
      if (scene == "pixels") {
        step([] {});
        step([] {});
        step([] {});
        step.Click([&] { return toolbar(292.0f); });
      }
    });
    ++frame;
  }
};

VoidResult Activate(App &app) {
  UiRegistry &ui = *app.Query<UiRegistry>();
  MOSAIC_TRY(
      app.Query<serialize::TypeRegistry>()->Register<check::Sign>("check.sign", "Sign", "Game"));
  MOSAIC_TRY_ASSIGN(Check *const made, app.EmplaceResource<Check>());
  made->app = &app;
  made->scene = SceneName();
  made->project = ProjectDirectory(made->scene);
  // A clock around the panel and the overlay of the module.
  const auto timed = [made](auto draw, Timing Check::*timing) {
    return [draw = std::move(draw), made, timing](UiFrame &frame) {
      const auto before = Clock::now();
      draw(frame);
      (made->*timing).Add(Milliseconds(Clock::now() - before));
    };
  };
  PanelDesc panel = *ui.FindPanel("assets");
  ui.RemovePanel("assets");
  panel.draw = timed(std::move(panel.draw), &Check::panel);
  MOSAIC_TRY(ui.AddPanel(std::move(panel)));
  OverlayDesc overlay = *std::ranges::find(ui.Overlays(), "assets.preview", &OverlayDesc::id);
  ui.RemoveOverlay("assets.preview");
  overlay.draw = timed(std::move(overlay.draw), &Check::overlay);
  MOSAIC_TRY(ui.AddOverlay(std::move(overlay)));
  MOSAIC_TRY(ui.AddPanel(
      {.id = "viewport", .title = "Viewport", .full_bleed = true, .draw = [](UiFrame &) {}}));
  return ui.AddOverlay({.id = "check", .order = 1, .draw = [made](UiFrame &) { made->Step(); }});
}

VoidResult Deactivate(App &app) {
  if (Check *check = app.Query<Check>()) {
    check->panel.Print("panel");
    check->overlay.Print("overlay");
  }
  UiRegistry &ui = *app.Query<UiRegistry>();
  ui.RemoveOverlay("check");
  ui.RemovePanel("viewport");
  app.RemoveResource<Check>();
  return {};
}

} // namespace

int main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0); // what was printed survives an abort
  const std::string scene = SceneName();
  const fs::path dir = ProjectDirectory(scene);
  if (scene == "big") {
    WriteBigProject(dir);
  } else if (scene != "empty") {
    WriteProject(dir);
  }
  const std::string project = dir.generic_string();
  std::vector<const char *> args(argv, argv + argc);
  if (scene != "empty") {
    args.insert(args.end(), {"--project", project.c_str()});
  }
  const ModuleDesc modules[] = {EditorCoreModule(),
                                EditorOutlinerModule(),
                                EditorInspectorModule(),
                                EditorAssetsModule(),
                                {.id = "check.assets",
                                 .version = {1, 0, 0},
                                 .deps = {{.id = "editor.assets"}, {.id = "editor.inspector"}},
                                 .activate = Activate,
                                 .deactivate = Deactivate}};
  return RunEditor(static_cast<int>(args.size()), args.data(), modules);
}
