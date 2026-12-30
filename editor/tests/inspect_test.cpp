#include <cstdlib>
#include <new>
#include <string>
#include <vector>

#include <glm/trigonometric.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/asset_guid.hpp>

#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_inspector/inspector_model.hpp"
#include "modules/editor_inspector/inspector_module.hpp"
#include "modules/editor_inspector/inspector_panel.hpp"
#include "modules/editor_outliner/outliner_model.hpp"
#include "modules/editor_outliner/outliner_module.hpp"
#include "modules/editor_theme/theme_service.hpp"

#include "editor_core_fixture.hpp"

namespace {

// Allocations made by this program's own code, to show that a refresh without a change makes none.
size_t *g_allocations = nullptr; // NOLINT: operator new has no other way to reach a counter

} // namespace

void *operator new(std::size_t size) {
  if (g_allocations != nullptr)
    ++*g_allocations;
  return std::malloc(size > 0u ? size : 1u); // NOLINT
}
void operator delete(void *pointer) noexcept { std::free(pointer); }              // NOLINT
void operator delete(void *pointer, std::size_t) noexcept { std::free(pointer); } // NOLINT

namespace test {

enum class Mood : u8 { Calm, Busy, Loud };
enum class Raw : u16 { Zero = 0u, One = 1u };

struct Stop {
  f32 at = 0.25f;
  std::string tag = "stop";
};

struct Every {
  f32 real = 1.0f;
  f64 precise = 2.0;
  i8 tiny = 1;
  i16 small = 2;
  i32 whole = 3;
  i64 large = 4;
  u8 byte = 5u;
  u16 word = 6u;
  u32 dword = 7u;
  u64 qword = 8u;
  bool flag = false;
  glm::vec2 pair{1.0f, 2.0f};
  glm::vec3 triple{1.0f, 2.0f, 3.0f};
  glm::vec4 quad{1.0f, 2.0f, 3.0f, 4.0f};
  glm::quat turn{1.0f, 0.0f, 0.0f, 0.0f};
  ecs::Entity friend_of{};
  std::string text = "before";
  std::string file = "meshes/a.mesh";
  Mood mood = Mood::Calm;
  Raw raw = Raw::Zero;
  assets::AssetRef asset{"textures/a.png"};
  assets::AssetGuid guid{};
  glm::vec3 tint{1.0f, 0.5f, 0.0f};
  u32 label_color = 0u;
  f32 angle = 0.0f;
  std::vector<f32> numbers{1.0f};
  std::vector<std::string> names{};
  std::vector<Stop> stops{};
  std::vector<Mood> moods{};
  Stop nested{};
};

struct Opaque {
  glm::mat4 matrix{1.0f};
  std::vector<ecs::Entity> others{};
};

struct Marker {};

/// Registered and taken away again while the list of components to add is open.
struct Reloaded {
  f32 value = 0.0f;
};

} // namespace test

MOSAIC_REFLECT_ENUM(::test::Mood, Calm, Busy, Loud)

MOSAIC_REFLECT_BEGIN(::test::Stop)
MOSAIC_REFLECT_FIELD(at)
MOSAIC_REFLECT_FIELD(tag)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::test::Every)
MOSAIC_REFLECT_FIELD_META(real, .label = "Real number", .tooltip = "tip", .unit = "kg", .min = 0.0,
                          .max = 10.0, .step = 0.5)
MOSAIC_REFLECT_FIELD(precise)
MOSAIC_REFLECT_FIELD(tiny)
MOSAIC_REFLECT_FIELD(small)
MOSAIC_REFLECT_FIELD(whole)
MOSAIC_REFLECT_FIELD(large)
MOSAIC_REFLECT_FIELD(byte)
MOSAIC_REFLECT_FIELD(word)
MOSAIC_REFLECT_FIELD(dword)
MOSAIC_REFLECT_FIELD(qword)
MOSAIC_REFLECT_FIELD(flag)
MOSAIC_REFLECT_FIELD(pair)
MOSAIC_REFLECT_FIELD(triple)
MOSAIC_REFLECT_FIELD(quad)
MOSAIC_REFLECT_FIELD(turn)
MOSAIC_REFLECT_FIELD(friend_of)
MOSAIC_REFLECT_FIELD(text)
MOSAIC_REFLECT_FIELD_AS(file, Path)
MOSAIC_REFLECT_FIELD(mood)
MOSAIC_REFLECT_FIELD(raw)
MOSAIC_REFLECT_FIELD(asset)
MOSAIC_REFLECT_FIELD(guid)
MOSAIC_REFLECT_FIELD_AS(tint, Color)
MOSAIC_REFLECT_FIELD_AS(label_color, Color)
MOSAIC_REFLECT_FIELD_AS(angle, Angle)
MOSAIC_REFLECT_FIELD(numbers)
MOSAIC_REFLECT_FIELD(names)
MOSAIC_REFLECT_FIELD(stops)
MOSAIC_REFLECT_FIELD(moods)
MOSAIC_REFLECT_FIELD(nested)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::test::Reloaded)
MOSAIC_REFLECT_FIELD(value)
MOSAIC_REFLECT_END()

MOSAIC_REFLECT_BEGIN(::test::Opaque)
MOSAIC_REFLECT_FIELD(matrix)
MOSAIC_REFLECT_FIELD(others)
MOSAIC_REFLECT_END()

namespace test {

struct Inspected : Editor {
  InspectorModel model{ctx, undo};

  Inspected() {
    REQUIRE(types.Register<Every>("test.every", "Every", "Test"));
    REQUIRE(types.Register<Opaque>("test.opaque", "Opaque", "Other"));
    REQUIRE(types.Register<Marker>("test.marker", "Marker", "Test"));
  }

  EditId Make(const char *name, const char *component = "test.every") {
    const EditId id = Create(name);
    Run(MakeAddComponent(ctx, id, component));
    return id;
  }
  Every &Of(EditId id) { return World().Get<Every>(At(id)); }
  const Section &SectionOf(std::string_view component) {
    model.Refresh();
    for (const Section &section : model.Sections())
      if (section.component == component)
        return section;
    FAIL("no section " << component);
    return model.Sections().front();
  }
  const FieldRow &Row(std::string_view id, std::string_view component = "test.every") {
    for (const FieldRow &row : SectionOf(component).rows)
      if (row.id == id)
        return row;
    static const FieldRow kNone{};
    FAIL("no row " << id);
    return kNone;
  }
  void Set(std::string_view id, const char *json) {
    const FieldPath path = Row(id).path;
    const auto value = JsonValue::Parse(json);
    REQUIRE(value);
    const auto done = model.Set("test.every", path, *value);
    REQUIRE_MESSAGE(done.has_value(), done.error().message);
    model.Seal();
  }
};

TEST_CASE("labels come from the meta or the field name") {
  CHECK(FieldLabel("casts_shadow") == "Casts shadow");
  CHECK(FieldLabel("fov") == "Fov");
  CHECK(FieldLabel("x", "Horizontal") == "Horizontal");
  CHECK(FieldLabel("") == "");
  CHECK(EnumeratorLabel("SPOT_LIGHT") == "Spot light");
  CHECK(EnumeratorLabel("HingeJoint") == "HingeJoint");
}

TEST_CASE("rows follow the open state and a search keeps the parents") {
  Editor editor;
  const EditId harbor = editor.Create("Harbor");
  const EditId dock = editor.Create("Dock", harbor);
  const EditId crate = editor.Create("Crate", dock);
  const EditId boat = editor.Create("Boat", harbor);
  const EditId sun = editor.Create("Sun");

  OutlinerRows rows;
  const auto build = [&](std::unordered_set<EditId> closed, const char *search) {
    rows.Build(editor.World(), editor.document.Roots(), editor.directory, closed, search);
    std::vector<EditId> ids;
    for (const OutlinerRow &row : rows.All())
      ids.push_back(row.id);
    return ids;
  };
  // The engine lists the newest child first.
  CHECK(build({}, "") == std::vector{harbor, boat, dock, crate, sun});
  CHECK(rows.All()[3].depth == 2u);
  CHECK(rows.All()[0].has_children);
  CHECK(rows.All()[0].open);
  CHECK(build({dock}, "") == std::vector{harbor, boat, dock, sun});
  CHECK(rows.All()[2].has_children);
  CHECK_FALSE(rows.All()[2].open);
  CHECK(build({harbor}, "") == std::vector{harbor, sun});
  CHECK(build({harbor}, "crat") == std::vector{harbor, dock, crate});
  CHECK(rows.All()[1].open);
  CHECK_FALSE(rows.All()[2].has_children);
  CHECK(build({}, "zzz").empty());
  CHECK(build({}, "  ") == std::vector{harbor, boat, dock, crate, sun});
}

TEST_CASE("a range runs from the anchor to the clicked line") {
  Editor editor;
  std::vector<EditId> ids;
  for (const char *name : {"a", "b", "c", "d"})
    ids.push_back(editor.Create(name));
  OutlinerRows rows;
  rows.Build(editor.World(), editor.document.Roots(), editor.directory, {}, "");
  CHECK(RangeSelection(rows, ids[1], ids[3]) == std::vector{ids[1], ids[2], ids[3]});
  CHECK(RangeSelection(rows, ids[2], ids[0]) == std::vector{ids[2], ids[1], ids[0]});
  CHECK(RangeSelection(rows, ids[2], ids[2]) == std::vector{ids[2]});
  CHECK(RangeSelection(rows, EditId::None, ids[2]) == std::vector{ids[2]});
}

TEST_CASE("drops refuse cycles and keep the order and the world pose") {
  Editor editor;
  const EditId a = editor.Create("a");
  const EditId b = editor.Create("b", a);
  const EditId c = editor.Create("c", b);
  const EditId x = editor.Create("x");
  const EditId y = editor.Create("y");
  editor.World().Get<ecs::TransformComponent>(editor.At(a)).position = {10.0f, 0.0f, 0.0f};

  const auto one = [](const EditId &id) { return std::span<const EditId>(&id, 1u); };
  CHECK_FALSE(CanDrop(editor.World(), editor.directory, one(a), a));
  CHECK_FALSE(CanDrop(editor.World(), editor.directory, one(a), c));
  CHECK_FALSE(CanDrop(editor.World(), editor.directory, one(b), a)); // already there
  CHECK_FALSE(CanDrop(editor.World(), editor.directory, one(a), EditId::None));
  CHECK(CanDrop(editor.World(), editor.directory, one(c), EditId::None));
  CHECK(CanDrop(editor.World(), editor.directory, one(x), c));

  const std::vector selected{c, x, b, y};
  CHECK(TopLevelOf(editor.World(), editor.directory, selected) == std::vector{x, b, y});

  const std::vector dragged{x, y};
  editor.Run(MakeDrop(editor.ctx, dragged, a));
  CHECK(editor.Children(a) == std::vector<std::string>{"x", "y", "b"});
  CHECK(editor.World().Get<ecs::TransformComponent>(editor.At(x)).position.x == -10.0f);
  editor.Undo(); // one step for both
  CHECK(editor.Children(a) == std::vector<std::string>{"b"});
}

TEST_CASE("typed degrees stay while the rotation is theirs") {
  EulerAngles angles;
  const glm::vec3 typed(10.0f, 135.0f, -20.0f); // beyond what eulerAngles returns for yaw
  const glm::quat turned = angles.Set(typed);
  CHECK(angles.Sync(turned) == typed);
  CHECK(angles.Sync(-turned) == typed);
  for (f32 yaw = 80.0f; yaw < 100.0f; yaw += 0.5f)
    CHECK(angles.Sync(angles.Set({0.0f, yaw, 0.0f})).y == yaw);
  // Another rotation, from elsewhere, is read anew.
  const glm::vec3 other = angles.Sync(glm::quat(glm::radians(glm::vec3(30.0f, 0.0f, 0.0f))));
  CHECK(other.x == doctest::Approx(30.0f));
  CHECK(other.y == doctest::Approx(0.0f));
}

TEST_CASE("the controls follow the registry") {
  Inspected editor;
  const EditId id = editor.Make("thing");
  const auto kind = [&](const char *row) { return editor.Row(row).kind; };
  CHECK(kind("real") == ControlKind::Number);
  CHECK(kind("qword") == ControlKind::Integer);
  CHECK(kind("flag") == ControlKind::Bool);
  CHECK(kind("pair") == ControlKind::Vector);
  CHECK(kind("turn") == ControlKind::Rotation);
  CHECK(kind("friend_of") == ControlKind::Entity);
  CHECK(kind("text") == ControlKind::Text);
  CHECK(kind("file") == ControlKind::Path);
  CHECK(kind("mood") == ControlKind::Enum);
  CHECK(kind("raw") == ControlKind::Integer);
  CHECK(kind("asset") == ControlKind::Asset);
  CHECK(kind("guid") == ControlKind::Text);
  CHECK(kind("tint") == ControlKind::Color);
  CHECK(kind("label_color") == ControlKind::PackedColor);
  CHECK(kind("numbers") == ControlKind::List);
  CHECK(kind("nested") == ControlKind::Group);
  CHECK(editor.Row("mood").enumerators == std::vector<std::string>{"Calm", "Busy", "Loud"});
  const FieldRow &real = editor.Row("real");
  CHECK(real.label == "Real number");
  CHECK(real.tooltip == "tip");
  CHECK(real.unit == "kg");
  CHECK(real.slider);
  CHECK(real.step == 0.5);
  CHECK(editor.Row("tiny").min == -128.0);
  CHECK(editor.Row("tiny").max == 127.0);
  CHECK_FALSE(editor.Row("tiny").slider);
  CHECK(editor.Row("angle").angle);
  CHECK(editor.Row("numbers.0").element);
  CHECK(editor.Row("nested.tag").depth == 1u);
  CHECK(editor.Row("names").can_add);
  CHECK(editor.Row("stops").can_add);
  CHECK(editor.Row("moods").can_add);
  (void)id;
}

TEST_CASE("every field type is edited through JSON, with undo and redo") {
  Inspected editor;
  const EditId other = editor.Create("other");
  const EditId id = editor.Make("thing");
  const size_t steps = editor.undo.Position();

  editor.Set("real", "2.5");
  editor.Set("precise", "0.125");
  editor.Set("tiny", "-7");
  editor.Set("small", "-300");
  editor.Set("whole", "-70000");
  editor.Set("large", "-5000000000");
  editor.Set("byte", "200");
  editor.Set("word", "60000");
  editor.Set("dword", "4000000000");
  editor.Set("qword", "9000000000");
  editor.Set("flag", "true");
  editor.Set("pair", "[5, 6]");
  editor.Set("triple", "[7, 8, 9]");
  editor.Set("quad", "[4, 3, 2, 1]");
  editor.Set("turn", "[0, 1, 0, 0]");
  editor.Set("text", "\"after\"");
  editor.Set("file", "\"meshes/b.mesh\"");
  editor.Set("mood", "\"Loud\"");
  editor.Set("raw", "1");
  editor.Set("asset", R"({"guid": "00000000000000000000000000000000", "path": "b.png"})");
  editor.Set("guid", "\"0123456789abcdef0123456789abcdef\"");
  editor.Set("tint", "[0, 1, 0]");
  editor.Set("label_color", "4278190335");
  editor.Set("angle", "1.5");
  editor.Set("numbers.0", "42");
  editor.Set("nested.tag", "\"inner\"");
  REQUIRE(editor.model.SetEntity("test.every", "friend_of", other));
  REQUIRE(editor.model.Append("test.every", editor.Row("numbers").path));
  REQUIRE(editor.model.Append("test.every", editor.Row("names").path));
  REQUIRE(editor.model.Append("test.every", editor.Row("stops").path));
  editor.Set("names.0", "\"first\"");
  REQUIRE(editor.model.Append("test.every", editor.Row("moods").path));
  CHECK(editor.Row("moods.0").kind == ControlKind::Enum);
  CHECK(editor.Row("moods.0").enumerators == std::vector<std::string>{"Calm", "Busy", "Loud"});
  editor.Set("moods.0", "\"Busy\"");
  editor.Set("stops.0.at", "0.75");

  const auto check = [&] {
    const Every &every = editor.Of(id);
    CHECK(every.real == 2.5f);
    CHECK(every.moods == std::vector{Mood::Busy});
    CHECK(every.precise == 0.125);
    CHECK(every.tiny == -7);
    CHECK(every.small == -300);
    CHECK(every.whole == -70000);
    CHECK(every.large == -5000000000);
    CHECK(every.byte == 200u);
    CHECK(every.word == 60000u);
    CHECK(every.dword == 4000000000u);
    CHECK(every.qword == 9000000000u);
    CHECK(every.flag);
    CHECK(every.pair == glm::vec2(5.0f, 6.0f));
    CHECK(every.triple == glm::vec3(7.0f, 8.0f, 9.0f));
    CHECK(every.quad == glm::vec4(4.0f, 3.0f, 2.0f, 1.0f));
    CHECK(every.turn.x == 1.0f);
    CHECK(every.turn.w == 0.0f);
    CHECK(every.friend_of == editor.At(other));
    CHECK(every.text == "after");
    CHECK(every.file == "meshes/b.mesh");
    CHECK(every.mood == Mood::Loud);
    CHECK(every.raw == Raw::One);
    CHECK(every.asset.path == "b.png");
    CHECK(every.guid.ToString() == "0123456789abcdef0123456789abcdef");
    CHECK(every.tint == glm::vec3(0.0f, 1.0f, 0.0f));
    CHECK(every.label_color == 0xFF0000FFu);
    CHECK(every.angle == 1.5f);
    CHECK(every.numbers == std::vector<f32>{42.0f, 42.0f});
    CHECK(every.names == std::vector<std::string>{"first"});
    REQUIRE(every.stops.size() == 1u);
    CHECK(every.stops[0].at == 0.75f);
    CHECK(every.stops[0].tag == "stop");
    CHECK(every.nested.tag == "inner");
  };
  check();
  const size_t done = editor.undo.Position();
  while (editor.undo.Position() > steps)
    editor.Undo();
  {
    const Every &every = editor.Of(id);
    CHECK(every.real == 1.0f);
    CHECK(every.tiny == 1);
    CHECK_FALSE(every.flag);
    CHECK(every.text == "before");
    CHECK(every.asset.path == "textures/a.png");
    CHECK(every.numbers == std::vector<f32>{1.0f});
    CHECK(every.stops.empty());
    CHECK_FALSE(every.friend_of.IsValid());
    CHECK(every.turn.w == 1.0f);
  }
  while (editor.undo.Position() < done)
    editor.Redo();
  check();

  REQUIRE(editor.model.Erase("test.every", editor.Row("numbers.0").path));
  CHECK(editor.Of(id).numbers == std::vector<f32>{42.0f});
  editor.Undo();
  CHECK(editor.Of(id).numbers.size() == 2u);
}

TEST_CASE("a field takes the files of its kind") {
  FieldRow row{.kind = ControlKind::Asset, .path = {{.key = "texture_path"}}};
  CHECK(PathOf(row).empty());
  CHECK(AcceptsAsset(row, "textures/sand.PNG"));
  CHECK_FALSE(AcceptsAsset(row, "meshes/crane.glb"));
  row.path = {{.key = "source_model_path"}};
  CHECK(AcceptsAsset(row, "meshes/crane.glb"));
  CHECK_FALSE(AcceptsAsset(row, "textures/sand.png"));

  // Without a telling name the present file decides, and an empty field takes any.
  row.path = {{.key = "graph_path"}};
  CHECK(AcceptsAsset(row, "textures/sand.png"));
  row.value = JsonValue::Parse(R"({"guid": "", "path": "graphs/walk.animgraph"})").value();
  CHECK(PathOf(row) == "graphs/walk.animgraph");
  CHECK(AcceptsAsset(row, "graphs/run.animgraph"));
  CHECK_FALSE(AcceptsAsset(row, "graphs/guard.btree"));
  CHECK_FALSE(AcceptsAsset(row, "textures/sand.png"));
  // What the field says about itself counts for more than its name.
  row.asset = "animgraph";
  row.value = JsonValue::Null();
  CHECK(AcceptsAsset(row, "graphs/run.animgraph"));
  CHECK_FALSE(AcceptsAsset(row, "textures/sand.png"));
  row.path = {{.key = "texture_path"}};
  row.asset = "sound";
  CHECK(AcceptsAsset(row, "sounds/step.ogg"));
  CHECK_FALSE(AcceptsAsset(row, "textures/sand.png"));
  row.asset = "font";
  CHECK(AcceptsAsset(row, "fonts/Sans.TTF"));
  CHECK_FALSE(AcceptsAsset(row, "textures/sand.png"));
  FieldRow text{.kind = ControlKind::Path, .path = {{.key = "file"}}, .value = JsonValue("a.wav")};
  CHECK(PathOf(text) == "a.wav");
  CHECK(AcceptsAsset(text, "b.ogg"));
  CHECK_FALSE(AcceptsAsset(text, "b.json"));
}

TEST_CASE("a very long list shows only its length") {
  Inspected editor;
  const EditId id = editor.Make("thing");
  editor.World().Get<Every>(editor.At(id)).numbers.assign(FieldRow::kMostElements + 1u, 1.0f);
  editor.model.Refresh();
  CHECK(editor.Row("numbers").value.Size() == FieldRow::kMostElements + 1u);
  CHECK_FALSE(editor.Row("numbers").can_add);
  for (const Section &section : editor.model.Sections()) {
    for (const FieldRow &row : section.rows)
      CHECK_FALSE(row.id.starts_with("numbers."));
  }
}

TEST_CASE("a rejected value changes nothing") {
  Inspected editor;
  const EditId id = editor.Make("thing");
  const size_t before = editor.undo.Position();
  CHECK_FALSE(editor.model.Set("test.every", editor.Row("tiny").path, JsonValue(i64{1000})));
  CHECK_FALSE(editor.model.Set("test.every", editor.Row("mood").path, JsonValue("Sleepy")));
  CHECK(editor.Of(id).tiny == 1);
  CHECK(editor.undo.Position() == before);
}

TEST_CASE("edits of one field merge until sealed") {
  Inspected editor;
  const EditId id = editor.Make("thing");
  const FieldPath path = editor.Row("real").path;
  const size_t before = editor.undo.Position();
  for (const f64 value : {2.0, 3.0, 4.0})
    REQUIRE(editor.model.Set("test.every", path, JsonValue(value)));
  CHECK(editor.undo.Position() == before + 1u);
  CHECK(editor.model.Refresh());
  CHECK(editor.Row("real").value.View().AsF64().value_or(0.0) == 4.0);
  editor.model.Seal();
  REQUIRE(editor.model.Set("test.every", path, JsonValue(5.0)));
  CHECK(editor.undo.Position() == before + 2u);
  editor.Undo();
  editor.Undo();
  CHECK(editor.Of(id).real == 1.0f);
}

TEST_CASE("several entities show shared components, marks and take one step") {
  Inspected editor;
  const EditId first = editor.Make("first");
  const EditId second = editor.Make("second");
  editor.Run(MakeAddComponent(editor.ctx, first, "light"));
  editor.Of(second).triple.y = 20.0f;
  editor.Of(second).text = "different";
  editor.selection.Set(std::vector{first, second});

  editor.model.Refresh();
  std::vector<std::string> shown;
  for (const Section &section : editor.model.Sections())
    shown.push_back(section.component);
  CHECK(shown == std::vector<std::string>{"transform", "test.every"});
  CHECK(editor.Row("triple").mixed);
  CHECK(editor.Row("triple").mixed_parts == 0b010u);
  CHECK(editor.Row("text").mixed);
  CHECK(editor.Row("text").text.front() == '\0');
  CHECK_FALSE(editor.Row("real").mixed);

  // One axis of all of them; the others keep their own.
  FieldPath x = editor.Row("triple").path;
  x.push_back({.index = 0u, .element = true});
  const size_t before = editor.undo.Position();
  REQUIRE(editor.model.Set("test.every", x, JsonValue(9.0)));
  CHECK(editor.undo.Position() == before + 1u);
  CHECK(editor.Of(first).triple == glm::vec3(9.0f, 2.0f, 3.0f));
  CHECK(editor.Of(second).triple == glm::vec3(9.0f, 20.0f, 3.0f));
  editor.Undo();
  CHECK(editor.Of(first).triple.x == 1.0f);
  CHECK(editor.Of(second).triple.x == 1.0f);

  REQUIRE(editor.model.Add("light")); // only the second lacks it
  CHECK(editor.World().Has<ecs::LightComponent>(editor.At(second)));
  editor.Undo();
  CHECK(editor.World().Has<ecs::LightComponent>(editor.At(first)));
  CHECK_FALSE(editor.World().Has<ecs::LightComponent>(editor.At(second)));

  editor.model.Refresh();
  REQUIRE(editor.model.Remove("test.every"));
  CHECK_FALSE(editor.World().Has<Every>(editor.At(first)));
  CHECK_FALSE(editor.World().Has<Every>(editor.At(second)));
  editor.Undo();
  CHECK(editor.Of(second).text == "different");
}

TEST_CASE("reset gives the defaults and clears references") {
  Inspected editor;
  const EditId other = editor.Create("other");
  const EditId id = editor.Make("thing");
  editor.Of(id).text = "changed";
  editor.Of(id).friend_of = editor.At(other);
  editor.model.Refresh();
  REQUIRE(editor.model.Reset("test.every"));
  CHECK(editor.Of(id).text == "before");
  CHECK_FALSE(editor.Of(id).friend_of.IsValid());
  editor.Undo();
  CHECK(editor.Of(id).text == "changed");
  CHECK(editor.Of(id).friend_of == editor.At(other));
}

TEST_CASE("components without a JSON form are listed, tags have no rows") {
  Inspected editor;
  const EditId id = editor.Make("thing", "test.opaque");
  editor.Run(MakeAddComponent(editor.ctx, id, "test.marker"));
  CHECK_FALSE(editor.SectionOf("test.opaque").has_json);
  CHECK(editor.SectionOf("test.opaque").rows.empty());
  CHECK(editor.SectionOf("test.marker").has_json);
  CHECK(editor.SectionOf("test.marker").rows.empty());
  CHECK_FALSE(editor.model.Reset("test.opaque"));
}

TEST_CASE("the components to add are matched and grouped") {
  Inspected editor;
  editor.Make("thing");
  editor.model.Refresh();
  const auto names = [&](const char *query) {
    std::vector<std::string> out;
    for (const serialize::ComponentTypeDesc *type : editor.model.Addable(query))
      out.push_back(type->stable_name);
    return out;
  };
  const std::vector<std::string> all = names("");
  CHECK(std::ranges::find(all, "test.every") == all.end()); // it has that
  CHECK(std::ranges::find(all, "transform") == all.end());
  CHECK(std::ranges::find(all, "name") == all.end());
  CHECK(std::ranges::find(all, "hierarchy") == all.end());
  CHECK(std::ranges::find(all, "world_transform") == all.end());
  CHECK(names("joi") == std::vector<std::string>{"joint"});
  CHECK(names("qqq").empty());
}

TEST_CASE("the open list of components to add follows the registry") {
  constexpr u16 kGame = 700u;
  Inspected editor;
  const EditId id = editor.Create("thing");
  const auto reload_in = [&] {
    const ModuleScope scope(kGame);
    REQUIRE(editor.types.Register<Reloaded>("test.reloaded", "Reloaded", "Game"));
  };
  const auto has = [&] { return editor.World().Has<Reloaded>(editor.At(id)); };

  Assets content;
  REQUIRE(content.MountPack(EDITOR_SOURCE_ASSETS_DIR).has_value());
  auto theme = ThemeService::Create(content, "twilight");
  REQUIRE(theme.has_value());
  auto app = App::Create({.install_crash_handler = false});
  REQUIRE(app.has_value());
  REQUIRE(app->Provide(theme->get()).has_value());
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  io.DisplaySize = ImVec2(400.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;

  InspectorPanel panel(editor.ctx, editor.undo);
  const auto frames = [&](int count) {
    for (int i = 0; i < count; ++i) {
      ImGui::NewFrame();
      ImGui::SetNextWindowSize(io.DisplaySize);
      ImGui::Begin("inspector");
      panel.Draw(*app);
      ImGui::End();
      ImGui::EndFrame();
    }
  };
  const auto open = [&] { return ImGui::GetCurrentContext()->OpenPopupStack.Size == 1; };
  const auto search = [&] {
    panel.RequestAddComponent();
    frames(4);
    REQUIRE(open());
    io.AddInputCharactersUTF8("Reloaded");
    frames(12);
  };
  const auto enter = [&] {
    io.AddKeyEvent(ImGuiKey_Enter, true);
    frames(2);
    io.AddKeyEvent(ImGuiKey_Enter, false);
    frames(2);
  };

  editor.selection.Set(std::vector{id});
  frames(2);

  // A type that a reload brings in is offered by the list that was open before.
  search();
  reload_in();
  enter();
  CHECK(has());
  CHECK_FALSE(open());

  // One that a reload takes away is not, and its description is not read again.
  editor.Undo();
  REQUIRE_FALSE(has());
  search();
  editor.types.UnregisterModule(kGame);
  enter();
  CHECK_FALSE(has());

  ImGui::DestroyContext();
}

TEST_CASE("values are read again only when something changed") {
  Inspected editor;
  const EditId id = editor.Create("thing");
  for (const char *component : {"light", "rigidbody", "test.every"})
    editor.Run(MakeAddComponent(editor.ctx, id, component));
  CHECK(editor.model.Refresh());
  size_t allocations = 0u;
  g_allocations = &allocations;
  bool rebuilt = false;
  for (int i = 0; i < 100; ++i)
    rebuilt = editor.model.Refresh() || rebuilt;
  g_allocations = nullptr;
  CHECK_FALSE(rebuilt);
  CHECK(allocations == 0u);
  // A change made without a command, such as a drag in the viewport.
  editor.World().Get<ecs::TransformComponent>(editor.At(id)).position.x = 4.0f;
  g_allocations = &allocations;
  rebuilt = editor.model.Refresh();
  g_allocations = nullptr;
  CHECK(rebuilt);
  CHECK(allocations > 0u); // the counter does see a rebuild
  CHECK_FALSE(editor.model.Refresh());
  editor.Run(MakeRemoveComponent(editor.ctx, id, "light"));
  CHECK(editor.model.Refresh());
}

TEST_CASE("overlays are updated in order, without being drawn") {
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app);
  UiRegistry panels;
  std::vector<std::pair<int, f32>> seen;
  int drawn = 0;
  const auto draw = [&](UiFrame &) { ++drawn; };
  REQUIRE(panels.AddOverlay({.id = "late", .order = 2, .draw = draw, .update = [&](App &, f32 dt) {
                               seen.emplace_back(2, dt);
                             }}));
  REQUIRE(panels.AddOverlay({.id = "none", .order = 1, .draw = draw}));
  REQUIRE(panels.AddOverlay({.id = "early", .draw = draw, .update = [&](App &running, f32 dt) {
                               CHECK(&running == &*app);
                               seen.emplace_back(0, dt);
                             }}));
  panels.Update(*app, 0.25f);
  CHECK(seen == std::vector<std::pair<int, f32>>{{0, 0.25f}, {2, 0.25f}});
  CHECK(drawn == 0);
}

TEST_CASE("the modules register their panels and commands and take them back") {
  auto created = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(created);
  App &app = *created;
  UiRegistry panels;
  ProjectManager project{"unused"};
  REQUIRE(app.Provide(&panels));
  REQUIRE(app.Provide(&project));
  ModuleManager modules;
  const std::vector<ModuleDesc> list{EditorCoreModule(), EditorOutlinerModule(),
                                     EditorInspectorModule()};
  REQUIRE(modules.ActivateModules(app, list));
  CHECK(panels.FindPanel("outliner") != nullptr);
  CHECK(panels.FindPanel("inspector") != nullptr);
  CommandRegistry &commands = *app.Query<CommandRegistry>();
  for (const char *id :
       {"entity.create", "entity.create_child", "entity.rename", "entity.add_component"})
    CHECK(commands.Find(id) != nullptr);
  CHECK_FALSE(commands.IsEnabled(app, "entity.rename"));
  REQUIRE(commands.Run(app, "entity.create"));
  CHECK(commands.IsEnabled(app, "entity.rename"));
  REQUIRE(commands.Run(app, "entity.create_child"));
  CHECK(app.Query<SceneDocument>()->Roots().size() == 1u);
  CHECK(app.Query<SceneDocument>()->World().EntityCount() == 2u);
  REQUIRE(modules.DeactivateAll(app));
  CHECK(panels.Panels().empty());
  app.Unprovide<UiRegistry>();
  app.Unprovide<ProjectManager>();
}

} // namespace test
