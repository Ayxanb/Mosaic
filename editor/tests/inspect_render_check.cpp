// A program to look at, not a CTest test: the editor with the outliner and the inspector on a scene
// with nested entities. Takes the options of mosaic_editor; --max-frames prints the CPU time of
// both panels. The environment variable INSPECT_CHECK_SCENE drives them into one state:
//   one       the crate with transform, light, rigidbody and collider selected (the default)
//   controls  an entity with one field of every other kind selected
//   camera    the camera selected        several    three entities selected
//   add       the list of components     rename     a line of the outliner as a text field
//   lower     the end of the controls: lists, nested values and a component without JSON
//   narrow    the inspector 240 px wide  folded     the hierarchy with closed entities and a search
//   empty     nothing selected           big        10,000 entities, scrolling
//   mouse     clicks, drags and keys, printing what they did

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

#include "host/editor_host.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/asset_preview.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_inspector/inspector_module.hpp"
#include "modules/editor_outliner/outliner_module.hpp"
#include "scripted_input.hpp"

namespace check {

enum class Surface : u8 { Wood, Metal, Water };

struct Stop {
  f32 at = 0.5f;
  std::string tag = "open";
};

struct Showcase {
  mosaic::ecs::Entity follows{};
  mosaic::assets::AssetRef material{"materials/harbor/oak_planks.material"};
  std::string heightmap = "textures/harbor_height.png";
  std::string note = "Weathered";
  Surface surface = Surface::Metal;
  glm::vec4 tint{0.8f, 0.35f, 0.1f, 1.0f};
  u8 quality = 3u;
  bool casts_shadow = true;
  glm::vec2 tiling{2.0f, 2.0f};
  std::vector<f32> weights{0.25f, 0.75f};
  std::vector<Stop> stops{Stop{}};
  glm::mat4 cached{1.0f};
};

} // namespace check

MOSAIC_REFLECT_ENUM(::check::Surface, Wood, Metal, Water)
MOSAIC_REFLECT_BEGIN(::check::Stop)
MOSAIC_REFLECT_FIELD(at)
MOSAIC_REFLECT_FIELD(tag)
MOSAIC_REFLECT_END()
MOSAIC_REFLECT_BEGIN(::check::Showcase)
MOSAIC_REFLECT_FIELD(follows)
MOSAIC_REFLECT_FIELD(material)
MOSAIC_REFLECT_FIELD_AS(heightmap, Path)
MOSAIC_REFLECT_FIELD(note)
MOSAIC_REFLECT_FIELD(surface)
MOSAIC_REFLECT_FIELD_AS(tint, Color)
MOSAIC_REFLECT_FIELD_META(quality, .tooltip = "Levels of detail", .min = 0.0, .max = 5.0)
MOSAIC_REFLECT_FIELD(casts_shadow)
MOSAIC_REFLECT_FIELD_META(tiling, .unit = "m")
MOSAIC_REFLECT_FIELD(weights)
MOSAIC_REFLECT_FIELD(stops)
MOSAIC_REFLECT_END()

// A component without a JSON form: an array of matrices has none.
struct Skin {
  std::vector<glm::mat4> poses{};
};
MOSAIC_REFLECT_BEGIN(::Skin)
MOSAIC_REFLECT_FIELD(poses)
MOSAIC_REFLECT_END()

namespace {

using namespace mosaic;
using namespace mosaic::editor;
using Clock = std::chrono::steady_clock;

// The first frames load fonts and pipelines.
constexpr u32 kWarmupFrames = 60u;

struct Timing {
  f64 total = 0.0;
  f64 worst = 0.0;
  u32 frames = 0u;
  void Add(f64 ms) {
    total += ms;
    worst = std::max(worst, ms);
    ++frames;
  }
  void Print(const char *what) const {
    if (frames > 0u)
      std::printf("%s: %.3f ms on average, %.3f ms at most, over %u frames\n", what, total / frames,
                  worst, frames);
  }
};

struct Check {
  std::string scene = "one";
  App *app = nullptr;
  u32 frame = 0u;
  Timing outliner{};
  Timing inspector{};
  size_t marked = 0u; // undo position before a drag
  Clock::time_point start{};
  Clock::time_point last{};
  EditId harbor{}, crane{}, crate{}, barrel{}, lamp{}, camera{}, showcase{}, buoy{};

  [[nodiscard]] float Scale() const { return ImGui::GetStyle().FontScaleMain; }
  [[nodiscard]] EditContext Context() const {
    return {*app->Query<SceneDocument>(), *app->Query<EntityDirectory>(),
            *app->Query<SelectionService>(), *app->Query<serialize::TypeRegistry>()};
  }
  [[nodiscard]] SelectionService &Selection() const { return *app->Query<SelectionService>(); }
  [[nodiscard]] ecs::World &World() const { return app->Query<SceneDocument>()->World(); }
  [[nodiscard]] ecs::Entity At(EditId id) const {
    return app->Query<EntityDirectory>()->Resolve(id);
  }
  void Run(const char *command) const {
    if (auto ran = app->Query<CommandRegistry>()->Run(*app, command); !ran)
      std::printf("%s: %s\n", command, ran.error().message.c_str());
  }

  EditId Make(const char *name, EditId parent, std::initializer_list<const char *> components) {
    UndoStack &undo = *app->Query<UndoStack>();
    NewEntity entity{.name = name, .parent = parent};
    for (const char *component : components)
      entity.components.push_back({.name = component});
    if (auto made = undo.Execute(MakeCreateEntity(Context(), std::move(entity))); !made)
      std::printf("%s: %s\n", name, made.error().message.c_str());
    return Selection().Primary();
  }

  void Scene() {
    // Children are listed newest first.
    camera = Make("Main camera", EditId::None, {"camera"});
    lamp = Make("Sun", EditId::None, {"light"});
    harbor = Make("Harbor", EditId::None, {});
    buoy = Make("", harbor, {});
    showcase = Make("Pier planks", harbor, {"check.showcase", "check.skin"});
    crane = Make("Harbor crane", harbor, {"rigidbody"});
    barrel = Make("Barrel", crane, {"light", "rigidbody", "collider"});
    crate = Make("Crate", crane, {"light", "rigidbody", "collider"});
    ecs::TransformComponent &transform = World().Get<ecs::TransformComponent>(At(crate));
    transform.position = {4.5f, 1.25f, -12.0f};
    transform.rotation = glm::quat(glm::radians(glm::vec3(0.0f, 35.0f, 0.0f)));
    World().Get<ecs::LightComponent>(At(crate)).color = {1.0f, 0.6f, 0.25f};
    World().Get<check::Showcase>(At(showcase)).follows = At(crane);
    Selection().Set(crate);
  }

  void Big() const {
    ecs::World &world = World();
    ecs::Entity parent{};
    for (u32 i = 0u; i < 10000u; ++i) {
      const ecs::Entity entity = world.Create();
      world.Add<ecs::NameComponent>(entity).Set("Rock " + std::to_string(i));
      ecs::AddTransform(world, entity);
      if (i % 100u == 0u)
        parent = entity;
      else
        (void)world::TrySetParent(world, entity, parent);
    }
  }

  void Key(ImGuiKey key, bool down) const { ImGui::GetIO().AddKeyEvent(key, down); }
  void Mouse(ImVec2 at) const { ImGui::GetIO().AddMousePosEvent(at.x, at.y); }
  void Button(bool down) const { ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down); }

  // The middle of a line of the outliner, counted from the top, at `x` of the list.
  [[nodiscard]] ImVec2 Line(int line, float x = 90.0f) const {
    for (const ImGuiWindow *window : ImGui::GetCurrentContext()->Windows) {
      if (std::string_view(window->Name).find("##hierarchy") != std::string_view::npos)
        return {window->Pos.x + x * Scale(),
                window->Pos.y + (static_cast<float>(line) * 27.0f + 13.0f) * Scale()};
    }
    return {};
  }

  [[nodiscard]] std::string Name(ecs::Entity entity) const {
    const auto *name = World().TryGetConst<ecs::NameComponent>(entity);
    return name != nullptr ? std::string(name->Get()) : "?";
  }
  [[nodiscard]] std::string ParentName(EditId id) const {
    const auto *links = World().TryGetConst<ecs::HierarchyComponent>(At(id));
    return links != nullptr && links->parent.IsValid() ? Name(links->parent) : "-";
  }
  void PrintSelection(const char *after) const {
    std::printf("%s:", after);
    for (const EditId id : Selection().Ids())
      std::printf(" [%s]", Name(At(id)).c_str());
    std::printf("\n");
  }

  // Lines of the list: 0 Main camera, 1 Sun, 2 Harbor, 3 Harbor crane, 4 Crate, 5 Barrel,
  // 6 Pier planks, 7 the unnamed one.
  void DriveMouse() {
    u32 at = 10u;
    const auto step = [&](auto &&action) {
      if (frame == at)
        action();
      at += 3u;
    };
    const auto click = [&](int line, ImGuiKey modifier = ImGuiKey_None) {
      step([&] {
        Mouse(Line(line));
        if (modifier != ImGuiKey_None)
          Key(modifier, true);
      });
      step([&] { Button(true); });
      step([&] { Button(false); });
      step([&] {
        if (modifier != ImGuiKey_None)
          Key(modifier, false);
      });
    };
    const auto drag = [&](int from, ImVec2 (*to)(const Check &)) {
      step([&] { Mouse(Line(from)); });
      step([&] { Button(true); });
      step([&] { Mouse({Line(from).x + 12.0f, Line(from).y}); });
      step([&] { Mouse(to(*this)); });
      step([] {});
      step([&] { Button(false); });
      step([] {});
    };
    const auto press = [&](ImGuiKey key) {
      step([&] { Key(key, true); });
      step([&] { Key(key, false); });
    };

    click(1);
    step([&] { PrintSelection("click on Sun"); });
    click(4, ImGuiMod_Shift);
    step([&] { PrintSelection("shift click on Crate"); });
    click(0, ImGuiMod_Ctrl);
    step([&] { PrintSelection("ctrl click on Main camera"); });
    click(5);
    step([&] { PrintSelection("click on Barrel"); });
    drag(5, [](const Check &c) { return c.Line(1); });
    step([&] { std::printf("Barrel dropped on Sun: parent %s\n", ParentName(barrel).c_str()); });
    step([&] { Run("edit.undo"); });
    step([&] { std::printf("undo: parent %s\n", ParentName(barrel).c_str()); });
    drag(2, [](const Check &c) { return c.Line(4); });
    step([&] {
      std::printf("Harbor dropped on its Crate: parent %s\n", ParentName(harbor).c_str());
    });
    drag(4, [](const Check &c) { return c.Line(12); });
    step([&] {
      std::printf("Crate dropped below the list: parent %s\n", ParentName(crate).c_str());
    });
    step([&] { Run("edit.undo"); });
    click(3, ImGuiKey_None);
    click(3, ImGuiKey_None); // a second click on the selected line renames
    step([&] { ImGui::GetIO().AddInputCharactersUTF8("Gantry"); });
    press(ImGuiKey_Enter);
    step([&] { std::printf("second click, typing, Enter: %s\n", Name(At(crane)).c_str()); });
    step([&] { Run("entity.rename"); });
    step([] {});
    step([&] { ImGui::GetIO().AddInputCharactersUTF8("Nothing"); });
    press(ImGuiKey_Escape);
    step([&] { std::printf("rename, typing, Escape: %s\n", Name(At(crane)).c_str()); });

    // The X of the crate's position: its inspector is found by its window.
    step([&] { Selection().Set(crate); });
    step([] {});
    const auto x_axis = [this] {
      const ImGuiWindow *window = ImGui::FindWindowByName("Inspector###inspector");
      return ImVec2(window->Pos.x + window->Size.x * 0.52f, window->Pos.y + 118.0f * Scale());
    };
    step([&] {
      marked = app->Query<UndoStack>()->Position();
      std::printf("position x before the drag: %.3f\n",
                  World().Get<ecs::TransformComponent>(At(crate)).position.x);
      Mouse(x_axis());
    });
    step([&] { Button(true); });
    step([&] { Mouse({x_axis().x + 40.0f, x_axis().y}); });
    step([&] { Mouse({x_axis().x + 80.0f, x_axis().y}); });
    step([&] { Button(false); });
    step([] {});
    step([&] {
      std::printf("after the drag: %.3f, %zu undo step\n",
                  World().Get<ecs::TransformComponent>(At(crate)).position.x,
                  app->Query<UndoStack>()->Position() - marked);
      Run("edit.undo");
      std::printf("after one undo: %.3f\n",
                  World().Get<ecs::TransformComponent>(At(crate)).position.x);
    });
  }

  [[nodiscard]] static ImGuiWindow &Inspector() {
    return *ImGui::FindWindowByName("Inspector###inspector");
  }

  // Each control of the showcase is used once; positions are those of a UI scale of 1.
  void DriveWidgets() {
    u32 at = 10u;
    const auto step = [&](auto &&action) {
      if (frame == at)
        action();
      at += 3u;
    };
    const auto click = [&](auto &&where) {
      step([&] { Mouse(where()); });
      step([&] { Button(true); });
      step([&] { Button(false); });
      step([] {});
    };
    // From the right edge, and from the top or, when negative, the bottom of the inspector.
    const auto inside = [](float from_right, float y) {
      return [from_right, y] {
        const ImGuiWindow &window = Inspector();
        return ImVec2(window.Pos.x + window.Size.x - from_right,
                      window.Pos.y + (y < 0.0f ? window.Size.y + y : y));
      };
    };
    const auto popup = [](float x, float y) {
      return [x, y] {
        const auto &open = ImGui::GetCurrentContext()->OpenPopupStack;
        if (open.empty()) {
          std::printf("no popup is open\n");
          return ImVec2(0.0f, 0.0f);
        }
        const ImGuiWindow *window = open.back().Window;
        return ImVec2(window->Pos.x + x, window->Pos.y + y);
      };
    };
    const auto press = [&](ImGuiKey key) {
      step([&] { Key(key, true); });
      step([&] { Key(key, false); });
    };
    const auto type = [&](const char *text) {
      step([text] { ImGui::GetIO().AddInputCharactersUTF8(text); });
    };
    const auto shown = [&]() -> const check::Showcase & {
      return World().Get<check::Showcase>(At(showcase));
    };
    const auto steps = [&] { return app->Query<UndoStack>()->Position(); };

    click(inside(120.0f, 368.0f));
    type("materials/rope.material");
    press(ImGuiKey_Enter);
    step([&] {
      std::printf("material typed: %s, guid valid %d\n", shown().material.path.c_str(),
                  static_cast<int>(shown().material.guid.IsValid()));
    });
    click(inside(36.0f, 368.0f));
    step([&] { std::printf("preview button: %s\n", app->Query<AssetPreview>()->Path().c_str()); });
    click(inside(36.0f, 335.0f));
    click(popup(40.0f, 53.0f));
    step([&] { std::printf("picker, None: follows is set %d\n", shown().follows.IsValid()); });
    click(inside(36.0f, 335.0f));
    step([&] { ImGui::GetIO().AddInputCharactersUTF8("barrel"); });
    step([] {});
    click(popup(40.0f, 74.0f));
    step([&] {
      std::printf("picker, search: follows %s\n",
                  shown().follows.IsValid() ? Name(shown().follows).c_str() : "-");
    });
    click(inside(120.0f, 467.0f));
    click(popup(40.0f, 18.0f));
    step([&] { std::printf("combo: surface %d\n", static_cast<int>(shown().surface)); });
    step([&] { marked = steps(); });
    click(inside(120.0f, 500.0f));
    step([&] { Mouse(popup(40.0f, 40.0f)()); });
    step([&] { Button(true); });
    step([&] { Mouse(popup(70.0f, 70.0f)()); });
    step([&] { Mouse(popup(100.0f, 90.0f)()); });
    step([&] { Button(false); });
    step([&] {
      std::printf("color drag: tint %.3f %.3f %.3f %.3f, %zu undo step\n", shown().tint.r,
                  shown().tint.g, shown().tint.b, shown().tint.a, steps() - marked);
    });
    press(ImGuiKey_Escape);
    click(inside(250.0f, 94.0f)); // folds the transform
    step([&] { ImGui::SetScrollY(&Inspector(), Inspector().ScrollMax.y); });
    step([] {});
    click(inside(176.0f, -437.0f));
    step([&] { std::printf("checkbox: casts_shadow %d\n", shown().casts_shadow); });
    click(inside(36.0f, -371.0f));
    step([&] { std::printf("add element: %zu weights\n", shown().weights.size()); });
    step([&] { ImGui::SetScrollY(&Inspector(), Inspector().ScrollMax.y); });
    step([] {});
    // One element more has moved the rows above the end up by one.
    click(inside(36.0f, -371.0f));
    step([&] {
      std::printf("remove element: %zu weights, first %.2f\n", shown().weights.size(),
                  shown().weights.front());
    });
    step([&] { ImGui::SetScrollY(&Inspector(), Inspector().ScrollMax.y); });
    step([] {});
    click(inside(36.0f, -106.0f));
    click(popup(40.0f, 38.0f));
    step([&] { std::printf("menu, Remove: has Skin %d\n", World().Has<Skin>(At(showcase))); });
    step([&] { Run("entity.add_component"); });
    step([] {});
    step([] {});
    type("joint");
    press(ImGuiKey_Enter);
    step([&] {
      std::printf("add component: has Joint %d\n", World().Has<ecs::JointComponent>(At(showcase)));
    });
    // Text that is still being typed when a click selects another entity.
    step([&] { ImGui::SetScrollY(&Inspector(), 0.0f); });
    step([] {});
    click(inside(120.0f, 51.0f));
    press(ImGuiKey_End);
    type(" east");
    click([this] { return Line(1); });
    step([&] {
      std::printf("name typed, then Sun clicked: [%s] [%s]\n", Name(At(showcase)).c_str(),
                  Name(At(lamp)).c_str());
    });
    step([&] { Selection().Set(showcase); });
    step([] {});
    step([&] { ImGui::SetScrollY(&Inspector(), Inspector().ScrollMax.y); });
    step([] {});
    click(inside(120.0f, -490.0f));
    press(ImGuiKey_End);
    type(" oak");
    click([this] { return Line(1); });
    step([&] { std::printf("note typed, then Sun clicked: %s\n", shown().note.c_str()); });
  }

  // Runs after the panels of the frame.
  void Step() {
    if (frame == 2u) {
      if (scene == "big") {
        Big();
      } else {
        Scene();
        if (scene == "camera")
          Selection().Set(camera);
        if (scene == "controls" || scene == "lower" || scene == "widgets")
          Selection().Set(showcase);
        if (scene == "several")
          Selection().Set(std::vector{lamp, barrel, crate});
        if (scene == "empty")
          Selection().Clear();
      }
      app->Query<UndoStack>()->Clear(); // an undo must not take the scene apart
    }
    if (scene == "several" && frame == 3u)
      World().Get<ecs::LightComponent>(At(barrel)).intensity = 4.0f;
    if (scene == "add" && frame == 20u) {
      Selection().Set(camera);
    }
    if (scene == "add" && frame == 25u)
      Run("entity.add_component");
    if (scene == "rename" && frame == 20u)
      Run("entity.rename");
    if (scene == "narrow") {
      if (frame == 5u) {
        if (ImGuiWindow *found = ImGui::FindWindowByName("###inspector"))
          ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), found);
      }
      if (frame == 7u) {
        ImGui::SetWindowPos("###inspector", ImVec2(700.0f * Scale(), 60.0f * Scale()));
        ImGui::SetWindowSize("###inspector", ImVec2(240.0f * Scale(), 800.0f * Scale()));
      }
    }
    if (scene == "folded") {
      // The arrow of the crane, then a search.
      if (frame == 10u)
        Mouse(Line(3, 22.0f));
      if (frame == 13u)
        Button(true);
      if (frame == 16u)
        Button(false);
      if (frame == 20u)
        Mouse({Line(0).x, Line(0).y - 45.0f * Scale()});
      if (frame == 23u)
        Button(true);
      if (frame == 26u)
        Button(false);
      if (frame == 30u && scene == "folded")
        ImGui::GetIO().AddInputCharactersUTF8("ar");
    }
    if (scene == "big") {
      if (frame == 10u)
        Run("edit.select_all");
      if (frame == 20u)
        Selection().Clear();
      // A click into the search field, text, and Escape to clear it.
      if (frame == 30u)
        Mouse({Line(0).x, Line(0).y - 45.0f * Scale()});
      if (frame == 33u)
        Button(true);
      if (frame == 35u)
        Button(false);
      if (frame == 39u)
        ImGui::GetIO().AddInputCharactersUTF8("77");
      if (frame == 45u || frame == 47u)
        Key(ImGuiKey_Escape, frame == 45u);
      for (ImGuiWindow *window : ImGui::GetCurrentContext()->Windows) {
        if (frame > kWarmupFrames &&
            std::string_view(window->Name).find("##hierarchy") != std::string_view::npos)
          ImGui::SetScrollY(window, static_cast<float>((frame * 937u) % 260000u));
      }
    }
    if (scene == "lower" && frame == 10u) {
      ImGuiWindow *window = ImGui::FindWindowByName("Inspector###inspector");
      ImGui::SetScrollY(window, window->ScrollMax.y);
    }
    if (scene == "mouse" || scene == "widgets") {
      // Input from the desktop, or losing the focus to another window, would come between the steps
      // of the script.
      if (frame == 0u)
        test::ShieldInput();
      test::Script([this] {
        if (scene == "mouse")
          DriveMouse();
        else
          DriveWidgets();
      });
    }

    last = Clock::now();
    if (++frame == kWarmupFrames)
      start = last;
  }
};

// Puts a clock around a panel's draw.
void Time(UiRegistry &panels, const char *id, Check &check, Timing Check::*timing) {
  PanelDesc panel = *panels.FindPanel(id);
  panels.RemovePanel(id);
  panel.draw = [draw = std::move(panel.draw), &check, timing, id](UiFrame &ui) {
    const auto before = Clock::now();
    draw(ui);
    const f64 ms = std::chrono::duration<f64, std::milli>(Clock::now() - before).count();
    if (check.frame >= kWarmupFrames)
      (check.*timing).Add(ms);
    // With 10,000 entities: the first draw, all of them selected, and a search.
    else if (check.scene == "big" &&
             (check.frame == 3u || check.frame == 11u || check.frame == 15u || check.frame == 40u))
      std::printf("frame %u, %s: %.3f ms\n", check.frame, id, ms);
  };
  (void)panels.AddPanel(std::move(panel));
}

VoidResult Activate(App &app) {
  UiRegistry &panels = *app.Query<UiRegistry>();
  serialize::TypeRegistry &types = *app.Query<serialize::TypeRegistry>();
  MOSAIC_TRY(types.Register<ecs::LightComponent>("light", "Light", "Rendering"));
  MOSAIC_TRY(types.Register<ecs::CameraComponent>("camera", "Camera", "Rendering"));
  MOSAIC_TRY(types.Register<ecs::RigidbodyComponent>("rigidbody", "Rigidbody", "Physics"));
  MOSAIC_TRY(types.Register<ecs::ColliderComponent>("collider", "Collider", "Physics"));
  MOSAIC_TRY(types.Register<ecs::JointComponent>("joint", "Joint", "Physics"));
  MOSAIC_TRY(types.Register<check::Showcase>("check.showcase", "Showcase", "Game"));
  MOSAIC_TRY(types.Register<Skin>("check.skin", "Skin", "Game"));
  MOSAIC_TRY_ASSIGN(Check *const made, app.EmplaceResource<Check>());
  made->app = &app;
  if (const char *scene = std::getenv("INSPECT_CHECK_SCENE"))
    made->scene = scene;
  Time(panels, "outliner", *made, &Check::outliner);
  Time(panels, "inspector", *made, &Check::inspector);
  MOSAIC_TRY(panels.AddPanel(
      {.id = "viewport", .title = "Viewport", .full_bleed = true, .draw = [](UiFrame &) {}}));
  return panels.AddOverlay({.id = "check", .draw = [made](UiFrame &) { made->Step(); }});
}

VoidResult Deactivate(App &app) {
  if (const Check *check = app.Query<Check>(); check != nullptr && check->frame > kWarmupFrames) {
    check->outliner.Print("outliner");
    check->inspector.Print("inspector");
    const f64 seconds = std::chrono::duration<f64>(check->last - check->start).count();
    std::printf("%.1f fps\n", static_cast<f64>(check->frame - kWarmupFrames) / seconds);
  }
  UiRegistry &panels = *app.Query<UiRegistry>();
  panels.RemoveOverlay("check");
  panels.RemovePanel("viewport");
  app.RemoveResource<Check>();
  return {};
}

} // namespace

int main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0); // what was printed survives an abort
  const ModuleDesc modules[] = {EditorCoreModule(),
                                EditorOutlinerModule(),
                                EditorInspectorModule(),
                                {.id = "check.inspect",
                                 .version = {1, 0, 0},
                                 .deps = {{.id = "editor.outliner"}, {.id = "editor.inspector"}},
                                 .activate = Activate,
                                 .deactivate = Deactivate}};
  return RunEditor(argc, argv, modules);
}
