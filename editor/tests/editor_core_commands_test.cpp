// Entity commands against real engine components.
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include <glm/ext/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <mosaic/ecs/transforms.hpp>

#include "editor_core_fixture.hpp"
#include "modules/editor_core/entity_clipboard.hpp"

namespace {

using namespace test;

struct Flaky {
  int value = 0;
};

// A type without reflected fields whose reader fails after `*budget` reads.
void RegisterFlaky(Editor &editor, int *budget) {
  auto type = serialize::DescribeComponent<Flaky>("test.flaky", "Flaky", "Test", 0u);
  type.read_json = [budget](ecs::World &world, ecs::Entity entity, JsonView data) -> VoidResult {
    world.Set<Flaky>(entity, Flaky{}); // partly written before the failure
    MOSAIC_TRY_ASSIGN(const i64 value, data.Find("value").value_or(JsonView{}).AsI64());
    if (*budget == 0) {
      return std::unexpected(Error{ErrorCategory::ParseFailure, "budget spent"});
    }
    --*budget;
    world.Get<Flaky>(entity).value = static_cast<int>(value);
    return {};
  };
  type.write_json = [](const ecs::World &world, ecs::Entity entity) -> Result<JsonValue> {
    const Flaky *flaky = world.TryGet<Flaky>(entity);
    if (!flaky) {
      return JsonValue::Null();
    }
    JsonValue object = JsonValue::Object();
    MOSAIC_TRY(object.Set("value", JsonValue(flaky->value)));
    return object;
  };
  REQUIRE(editor.types.Register(std::move(type)));
}

JsonValue Json(const char *text) { return JsonValue::Parse(text).value(); }

JsonValue Read(Editor &editor, EditId id, const char *component) {
  return editor.types.Find(component)->write_json(editor.World(), editor.At(id)).value();
}

glm::vec3 WorldPosition(Editor &editor, EditId id) {
  world::UpdateTransforms(editor.World(), 1u);
  return glm::vec3(editor.World().Get<ecs::WorldTransformComponent>(editor.At(id)).world[3]);
}

} // namespace

TEST_CASE("create, rename and their undo") {
  Editor editor;
  const EditId root = editor.Create("Root");
  const std::vector<u8> before = editor.Blob();
  const EditId child = editor.Create("Child", root);
  CHECK(editor.undo.UndoLabel() == "Create Child");
  CHECK(editor.selection.Primary() == child);
  CHECK(editor.World().Has<ecs::TransformComponent>(editor.At(child)));
  CHECK(editor.World().Get<ecs::HierarchyComponent>(editor.At(child)).parent == editor.At(root));

  editor.Undo();
  CHECK(editor.Blob() == before);
  CHECK_FALSE(editor.At(child).IsValid());
  CHECK(editor.selection.Primary() == root);
  editor.Redo();
  CHECK(editor.Name(editor.At(child)) == "Child");

  const std::vector<u8> named = editor.Blob();
  editor.Run(MakeRenameEntity(editor.ctx, child, "Kid"));
  CHECK(editor.undo.UndoLabel() == "Rename Child");
  CHECK(editor.Name(editor.At(child)) == "Kid");
  editor.Undo();
  CHECK(editor.Blob() == named);

  // 40 two-byte characters do not fit; the name must end on a whole one.
  std::string accented;
  for (int i = 0; i < 40; ++i) {
    accented += "\xC3\xA9";
  }
  editor.Run(MakeRenameEntity(editor.ctx, child, accented));
  CHECK(editor.Name(editor.At(child)) == accented.substr(0u, 62u));

  CHECK_FALSE(
      editor.undo.Execute(MakeCreateEntity(editor.ctx, {.name = "x", .parent = EditId{999}})));
  CHECK_FALSE(editor.undo.Execute(MakeRenameEntity(editor.ctx, EditId{999}, "x")));
}

TEST_CASE("undoing a deletion restores components, hierarchy, order, references and selection") {
  Editor editor;
  const EditId root = editor.Create("Root");
  const EditId a = editor.Create("A", root);
  const EditId b = editor.Create("B", root);
  editor.Create("C", root);
  const EditId grandchild = editor.Create("B1", b);
  const EditId outsider = editor.Create("Outsider");
  ecs::World &world = editor.World();

  world.Add<ecs::LightComponent>(editor.At(b)).intensity = 7.5f;
  world.Add<ecs::RigidbodyComponent>(editor.At(b)).mass = 12.0f;
  world.Add<ecs::FolderComponent>(editor.At(b)).label_color = 0xff00ffu;
  world.Add<ecs::JointComponent>(editor.At(b)).connected_entity = editor.At(a);
  Link inner;
  inner.target = editor.At(b);
  inner.others = {editor.At(outsider), editor.At(b)};
  inner.note = "deep in the tree";
  world.Add<Link>(editor.At(grandchild), inner);
  // References from survivors into the deleted subtree, in a field and in a list.
  world.Add<ecs::JointComponent>(editor.At(a)).connected_entity = editor.At(b);
  Link into;
  into.target = editor.At(grandchild);
  into.others = {editor.At(a), editor.At(grandchild), editor.At(b)};
  world.Add<Link>(editor.At(outsider), into);
  world.AddRelation<Owns>(editor.At(b), editor.At(a));
  world.AddRelation<Owns>(editor.At(outsider), editor.At(grandchild));
  const std::vector<EditId> selected{grandchild, a, b};
  editor.selection.Set(selected);

  const std::vector<u8> before = editor.Blob();
  const std::vector<EditId> order = editor.directory.Order(world);
  const std::vector<std::string> siblings = editor.Children(root);
  CHECK(siblings == std::vector<std::string>{"C", "B", "A"});

  // Naming the parent and its child counts the subtree once.
  const std::vector<EditId> doomed{b, grandchild};
  editor.Run(MakeDeleteEntities(editor.ctx, doomed));
  CHECK_FALSE(editor.At(b).IsValid());
  CHECK_FALSE(editor.At(grandchild).IsValid());
  CHECK(world.EntityCount() == 4u);
  CHECK(editor.Children(root) == std::vector<std::string>{"C", "A"});
  CHECK(std::vector(editor.selection.Ids().begin(), editor.selection.Ids().end()) ==
        std::vector{a});
  CHECK_FALSE(world.IsValid(world.Get<ecs::JointComponent>(editor.At(a)).connected_entity));

  for (int round = 0; round < 2; ++round) {
    editor.Undo();
    CHECK(editor.Blob() == before);
    CHECK(editor.directory.Order(world) == order);
    CHECK(editor.Children(root) == siblings);
    CHECK(std::vector(editor.selection.Ids().begin(), editor.selection.Ids().end()) == selected);
    CHECK(world.Get<ecs::LightComponent>(editor.At(b)).intensity == 7.5f);
    CHECK(world.Get<ecs::RigidbodyComponent>(editor.At(b)).mass == 12.0f);
    CHECK(world.Get<ecs::FolderComponent>(editor.At(b)).label_color == 0xff00ffu);
    CHECK(world.Get<ecs::JointComponent>(editor.At(a)).connected_entity == editor.At(b));
    CHECK(world.Get<ecs::JointComponent>(editor.At(b)).connected_entity == editor.At(a));
    const Link &restored = world.Get<Link>(editor.At(grandchild));
    CHECK(restored.target == editor.At(b));
    CHECK(restored.others == std::vector{editor.At(outsider), editor.At(b)});
    CHECK(restored.note == "deep in the tree");
    const Link &kept = world.Get<Link>(editor.At(outsider));
    CHECK(kept.target == editor.At(grandchild));
    CHECK(kept.others == std::vector{editor.At(a), editor.At(grandchild), editor.At(b)});
    CHECK(world.HasRelation<Owns>(editor.At(b), editor.At(a)));
    CHECK(world.HasRelation<Owns>(editor.At(outsider), editor.At(grandchild)));
    editor.Redo();
  }

  // A reference survives when its owner is deleted later and both deletions are undone.
  editor.Undo();
  const std::vector<EditId> target{b};
  const std::vector<EditId> owner{a};
  editor.Run(MakeDeleteEntities(editor.ctx, target));
  editor.Run(MakeDeleteEntities(editor.ctx, owner));
  editor.Undo();
  editor.Undo();
  CHECK(world.Get<ecs::JointComponent>(editor.At(a)).connected_entity == editor.At(b));
  CHECK(editor.Blob() == before);

  CHECK_FALSE(editor.undo.Execute(MakeDeleteEntities(editor.ctx, {})));
  const std::vector<EditId> unknown{a, EditId{999}};
  CHECK_FALSE(editor.undo.Execute(MakeDeleteEntities(editor.ctx, unknown)));
  CHECK(editor.Blob() == before);
}

TEST_CASE("undoing a deletion keeps the order of roots") {
  Editor editor;
  const EditId a = editor.Create("A");
  const EditId b = editor.Create("B");
  editor.Create("C");
  const auto names = [&] {
    std::vector<std::string> out;
    for (const ecs::Entity root : editor.document.Roots()) {
      out.push_back(editor.Name(root));
    }
    return out;
  };
  const std::vector<EditId> doomed{a, b};
  editor.Run(MakeDeleteEntities(editor.ctx, doomed));
  CHECK(names() == std::vector<std::string>{"C"});
  editor.Undo();
  CHECK(names() == std::vector<std::string>{"A", "B", "C"});
}

TEST_CASE("duplicate copies the subtree next to the original and remaps inner references") {
  Editor editor;
  const EditId root = editor.Create("Root");
  editor.Create("A", root);
  const EditId b = editor.Create("B", root);
  editor.Create("C", root);
  const EditId leaf = editor.Create("B1", b);
  const EditId outsider = editor.Create("Outsider");
  ecs::World &world = editor.World();
  world.Add<ecs::LightComponent>(editor.At(leaf)).range = 3.0f;
  Link link;
  link.target = editor.At(leaf);
  link.others = {editor.At(outsider), editor.At(b)};
  world.Add<Link>(editor.At(b), link);
  world.AddRelation<Owns>(editor.At(b), editor.At(outsider));
  world.AddRelation<Owns>(editor.At(outsider), editor.At(b));
  editor.selection.Set(outsider);
  const std::vector<u8> before = editor.Blob();

  const std::vector<EditId> ids{b, leaf};
  editor.Run(MakeDuplicateEntities(editor.ctx, ids));
  CHECK(editor.undo.UndoLabel() == "Duplicate 2 entities");
  const EditId copy = editor.selection.Primary();
  CHECK(editor.selection.Ids().size() == 1u);
  CHECK(copy != b);
  CHECK(editor.Children(root) == std::vector<std::string>{"C", "B", "B", "A"});
  CHECK(world.Get<ecs::HierarchyComponent>(editor.At(b)).next_sibling == editor.At(copy));
  const ecs::Entity copied_leaf = world.Get<ecs::HierarchyComponent>(editor.At(copy)).first_child;
  REQUIRE(world.IsValid(copied_leaf));
  CHECK(copied_leaf != editor.At(leaf));
  CHECK(world.Get<ecs::LightComponent>(copied_leaf).range == 3.0f);
  const Link &copied = world.Get<Link>(editor.At(copy));
  CHECK(copied.target == copied_leaf);
  CHECK(copied.others == std::vector{editor.At(outsider), editor.At(copy)});
  CHECK(world.HasRelation<Owns>(editor.At(copy), editor.At(outsider)));
  CHECK_FALSE(world.HasRelation<Owns>(editor.At(outsider), editor.At(copy)));
  CHECK(world.Get<Link>(editor.At(b)).target == editor.At(leaf));

  const std::vector<u8> after = editor.Blob();
  editor.Undo();
  CHECK(editor.Blob() == before);
  CHECK(editor.selection.Primary() == outsider);
  editor.Redo();
  CHECK(editor.Blob() == after);
  CHECK(editor.selection.Primary() == copy);
}

TEST_CASE("reparent keeps the world pose, refuses cycles and undoes exactly") {
  Editor editor;
  const EditId parent = editor.Create("Parent");
  const EditId entity = editor.Create("Entity");
  const EditId child = editor.Create("Child", entity);
  ecs::World &world = editor.World();
  auto &pose = world.Get<ecs::TransformComponent>(editor.At(parent));
  pose.position = {3.0f, -1.0f, 2.0f};
  pose.rotation = glm::angleAxis(0.7f, glm::vec3(0.0f, 1.0f, 0.0f));
  pose.scale = {2.0f, 2.0f, 2.0f};
  world.Get<ecs::TransformComponent>(editor.At(entity)).position = {1.0f, 2.0f, 3.0f};
  const glm::vec3 before_world = WorldPosition(editor, entity);
  const std::vector<u8> before = editor.Blob();

  editor.Run(MakeReparent(editor.ctx, entity, parent, true));
  CHECK(glm::length(WorldPosition(editor, entity) - before_world) < 1e-4f);
  CHECK(world.Get<ecs::TransformComponent>(editor.At(entity)).scale.x == doctest::Approx(0.5f));
  editor.Undo();
  WorldPosition(editor, entity);
  CHECK(editor.Blob() == before);
  CHECK_FALSE(world.Has<ecs::HierarchyComponent>(editor.At(parent)));

  editor.Run(MakeReparent(editor.ctx, entity, parent, false));
  CHECK(world.Get<ecs::TransformComponent>(editor.At(entity)).position ==
        glm::vec3(1.0f, 2.0f, 3.0f));
  CHECK(glm::length(WorldPosition(editor, entity) - before_world) > 1.0f);

  for (const EditId target : {entity, child}) {
    const std::vector<u8> unchanged = editor.Blob();
    const auto cycle = editor.undo.Execute(MakeReparent(editor.ctx, entity, target, true));
    REQUIRE_FALSE(cycle);
    CHECK(cycle.error().category == ErrorCategory::InvalidArgument);
    CHECK(editor.Blob() == unchanged);
  }

  // Back among siblings at the old place.
  editor.Create("Second", parent);
  editor.Create("Third", parent);
  editor.Run(MakeReparent(editor.ctx, entity, EditId::None, false));
  editor.Undo();
  CHECK(editor.Children(parent) == std::vector<std::string>{"Third", "Second", "Entity"});

  world.Get<ecs::TransformComponent>(editor.At(parent)).scale = glm::vec3(0.0f);
  editor.Run(MakeReparent(editor.ctx, entity, EditId::None, false));
  CHECK_FALSE(editor.undo.Execute(MakeReparent(editor.ctx, entity, parent, true)));
}

TEST_CASE("pose edits merge per set of entities") {
  Editor editor;
  const EditId a = editor.Create("A");
  const EditId b = editor.Create("B");
  const std::vector<u8> start = editor.Blob();
  const auto move = [&](EditId id, float from, float to) {
    PoseEdit edit{.id = id};
    edit.before.position.x = from;
    edit.after.position.x = to;
    return std::vector{edit};
  };
  const size_t count = editor.undo.Count();
  editor.undo.Seal();
  editor.Run(MakeSetPoses(editor.ctx, move(a, 0.0f, 1.0f)));
  editor.Run(MakeSetPoses(editor.ctx, move(a, 1.0f, 2.0f)));
  CHECK(editor.undo.Count() == count + 1u);
  CHECK(editor.undo.UndoLabel() == "Move A");
  editor.Run(MakeSetPoses(editor.ctx, move(b, 0.0f, 5.0f)));
  CHECK(editor.undo.Count() == count + 2u);
  editor.Undo();
  editor.Undo();
  CHECK(editor.Blob() == start);

  std::vector<PoseEdit> both = move(a, 0.0f, 9.0f);
  both.push_back({.id = EditId{999}});
  CHECK_FALSE(editor.undo.Execute(MakeSetPoses(editor.ctx, both)));
  CHECK(editor.Blob() == start);
}

TEST_CASE("add, remove and set components") {
  Editor editor;
  const EditId id = editor.Create("Lamp");
  ecs::World &world = editor.World();
  const std::vector<u8> bare = editor.Blob();

  editor.Run(MakeAddComponent(editor.ctx, id, "light"));
  CHECK(world.Has<ecs::LightComponent>(editor.At(id)));
  CHECK_FALSE(editor.undo.Execute(MakeAddComponent(editor.ctx, id, "light")));
  CHECK_FALSE(editor.undo.Execute(MakeAddComponent(editor.ctx, id, "nothing")));
  CHECK_FALSE(editor.undo.Execute(MakeAddComponent(editor.ctx, id, "hierarchy")));
  CHECK_FALSE(editor.undo.Execute(MakeRemoveComponent(editor.ctx, id, "rigidbody")));
  editor.Undo();
  CHECK(editor.Blob() == bare);
  editor.Redo();

  world.Add<ecs::JointComponent>(editor.At(id)).connected_entity = editor.At(id);
  world.Get<ecs::LightComponent>(editor.At(id)).intensity = 4.0f;
  const std::vector<u8> equipped = editor.Blob();
  editor.Run(MakeRemoveComponent(editor.ctx, id, "joint"));
  editor.Run(MakeRemoveComponent(editor.ctx, id, "light"));
  editor.Run(MakeRemoveComponent(editor.ctx, id, "transform"));
  CHECK_FALSE(world.Has<ecs::WorldTransformComponent>(editor.At(id)));
  editor.Undo();
  editor.Undo();
  editor.Undo();
  CHECK(editor.Blob() == equipped);

  // Set through JSON, merged per field.
  const auto set = [&](const char *component, const char *field, JsonValue value) {
    editor.Run(MakeSetComponentJson(editor.ctx, component, field,
                                    {{id, Read(editor, id, component), std::move(value)}}));
  };
  editor.undo.Seal();
  const size_t count = editor.undo.Position();
  set("light", "intensity", Json(R"({"intensity": 1.0})"));
  set("light", "intensity", Json(R"({"intensity": 2.0})"));
  CHECK(editor.undo.Position() == count + 1u);
  set("light", "range", Json(R"({"intensity": 2.0, "range": 1.0})"));
  set("light", "", Json(R"({"range": 2.0})"));
  set("light", "", Json(R"({"range": 3.0})"));
  CHECK(editor.undo.Position() == count + 4u);
  while (editor.undo.Position() > count) {
    editor.Undo();
  }
  CHECK(editor.Blob() == equipped);

  // The engine's own readers for name and transform, on a component that is already there.
  set("transform", "position", Json(R"({"position": [1.0, 2.0, 3.0]})"));
  set("name", "name", Json(R"({"name": "Sun"})"));
  CHECK(world.Get<ecs::TransformComponent>(editor.At(id)).position == glm::vec3(1, 2, 3));
  CHECK(editor.Name(editor.At(id)) == "Sun");
  editor.Undo();
  editor.Undo();
  CHECK(editor.Blob() == equipped);

  const auto bad = editor.undo.Execute(
      MakeSetComponentJson(editor.ctx, "light", "range",
                           {{id, Read(editor, id, "light"), Json(R"({"range": "far"})")}}));
  CHECK_FALSE(bad);
  CHECK(editor.Blob() == equipped);
  // A list of entities has no JSON form.
  world.Add<Link>(editor.At(id));
  const std::vector<u8> linked = editor.Blob();
  const auto formless = editor.undo.Execute(
      MakeSetComponentJson(editor.ctx, "test.link", "", {{id, Json("{}"), Json("{}")}}));
  REQUIRE_FALSE(formless);
  CHECK(formless.error().category == ErrorCategory::UnsupportedFormat);
  CHECK(editor.Blob() == linked);
}

TEST_CASE("an entity is created with its components in one step") {
  Editor editor;
  const EditId root = editor.Create("Root");
  const std::vector<u8> before = editor.Blob();
  const auto lamp = [&](const char *component, const char *data) {
    return MakeCreateEntity(editor.ctx, {.name = "Lamp",
                                         .parent = root,
                                         .pose = {.position = {1.0f, 2.0f, 3.0f}},
                                         .components = {{.name = "rigidbody"},
                                                        {.name = component, .data = Json(data)}}});
  };
  editor.Run(lamp("light", R"({"intensity": 5.0})"));
  const EditId id = editor.selection.Primary();
  ecs::World &world = editor.World();
  const std::vector<u8> after = editor.Blob();
  CHECK(world.Get<ecs::TransformComponent>(editor.At(id)).position == glm::vec3(1, 2, 3));
  CHECK(world.Has<ecs::RigidbodyComponent>(editor.At(id)));
  CHECK(world.Get<ecs::LightComponent>(editor.At(id)).intensity == 5.0f);
  editor.Undo();
  CHECK(editor.Blob() == before);
  editor.Redo();
  CHECK(editor.Blob() == after);
  CHECK(editor.selection.Primary() == id);
  editor.Undo();

  // Nothing is left of an entity that cannot be completed.
  CHECK_FALSE(editor.undo.Execute(lamp("light", R"({"intensity": "bright"})")));
  CHECK_FALSE(editor.undo.Execute(lamp("missing", "{}")));
  CHECK_FALSE(editor.undo.Execute(lamp("rigidbody", "{}")));
  CHECK_FALSE(editor.undo.Execute(lamp("test.link", "{}"))); // has no JSON form
  CHECK(editor.Blob() == before);
  CHECK(editor.selection.Primary() == root);
}

TEST_CASE("one edit covers several entities, and a drag of it is one step") {
  Editor editor;
  std::vector<EditId> lamps;
  for (const char *name : {"A", "B", "C"}) {
    editor.Run(MakeCreateEntity(editor.ctx, {.name = name, .components = {{.name = "light"}}}));
    lamps.push_back(editor.selection.Primary());
  }
  const std::vector<u8> before = editor.Blob();
  const size_t steps = editor.undo.Position();
  const auto set = [&](const char *value) {
    std::vector<ComponentEdit> edits;
    for (const EditId id : lamps)
      edits.push_back({id, Read(editor, id, "light"), Json(value)});
    return MakeSetComponentJson(editor.ctx, "light", "intensity", std::move(edits));
  };
  const auto intensity = [&](size_t i) {
    return editor.World().Get<ecs::LightComponent>(editor.At(lamps[i])).intensity;
  };
  editor.undo.Seal();
  editor.Run(set(R"({"intensity": 2.0})"));
  editor.Run(set(R"({"intensity": 3.0})"));
  CHECK(editor.undo.Position() == steps + 1u);
  CHECK((intensity(0u) == 3.0f && intensity(1u) == 3.0f && intensity(2u) == 3.0f));
  editor.Undo();
  CHECK(editor.Blob() == before);

  // Two of three is another edit.
  editor.Redo();
  lamps.pop_back();
  editor.Run(set(R"({"intensity": 4.0})"));
  editor.Run(set(R"({"intensity": 5.0})"));
  CHECK(editor.undo.Position() == steps + 2u);
}

TEST_CASE("entity references are edited by themselves and survive other edits") {
  Editor editor;
  const EditId door = editor.Create("Door");
  const EditId gate = editor.Create("Gate");
  const EditId frame = editor.Create("Frame");
  ecs::World &world = editor.World();
  const std::vector<EditId> hinged{door, gate};
  for (const EditId id : hinged)
    editor.Run(MakeAddComponent(editor.ctx, id, "joint"));
  const auto connected = [&](EditId id) {
    return world.Get<ecs::JointComponent>(editor.At(id)).connected_entity;
  };
  world.Get<ecs::JointComponent>(editor.At(gate)).connected_entity = editor.At(door);
  const std::vector<u8> before = editor.Blob();
  const auto set = [&](const char *component, const char *field, EditId target) {
    return MakeSetEntityField(editor.ctx, hinged, component, field, target);
  };

  editor.Run(set("joint", "connected_entity", frame));
  CHECK(connected(door) == editor.At(frame));
  CHECK(connected(gate) == editor.At(frame));
  // Editing the rest of the component leaves the reference alone.
  editor.Run(MakeSetComponentJson(editor.ctx, "joint", "",
                                  {{door, Read(editor, door, "joint"), Json("{}")}}));
  CHECK(connected(door) == editor.At(frame));
  editor.Undo();
  editor.Undo();
  CHECK(connected(gate) == editor.At(door));
  CHECK(editor.Blob() == before);

  // The target is found again after it was deleted and restored.
  editor.Redo();
  editor.Run(MakeDeleteEntities(editor.ctx, std::span(&frame, 1u)));
  editor.Undo();
  CHECK(connected(door) == editor.At(frame));
  editor.Run(set("joint", "connected_entity", EditId::None));
  CHECK_FALSE(connected(door).IsValid());

  CHECK_FALSE(editor.undo.Execute(set("joint", "connected_entity", EditId{999})));
  CHECK_FALSE(editor.undo.Execute(set("joint", "type", frame)));
  CHECK_FALSE(editor.undo.Execute(set("light", "type", frame)));
}

TEST_CASE("a failure in the third of five entities leaves the world unchanged") {
  Editor editor;
  int budget = 1000;
  RegisterFlaky(editor, &budget);
  ecs::World &world = editor.World();
  const EditId root = editor.Create("Root");
  std::vector<EditId> five;
  for (int i = 0; i < 5; ++i) {
    five.push_back(editor.Create(("E" + std::to_string(i)).c_str(), root));
    world.Add<Flaky>(editor.At(five.back())).value = i;
  }
  world.Add<Link>(editor.At(root)).target = editor.At(five[1]);
  editor.selection.Set(five[0]);
  const std::vector<u8> before = editor.Blob();
  const auto unchanged = [&] {
    CHECK(editor.Blob() == before);
    CHECK(world.EntityCount() == 6u);
    CHECK(world.ComponentCount<Flaky>() == 5u);
    for (int i = 0; i < 5; ++i) {
      CHECK(world.Get<Flaky>(editor.At(five[static_cast<size_t>(i)])).value == i);
    }
  };

  budget = 2;
  CHECK_FALSE(editor.undo.Execute(MakeDuplicateEntities(editor.ctx, five)));
  unchanged();
  CHECK(editor.selection.Primary() == five[0]);

  editor.Run(MakeDeleteEntities(editor.ctx, five));
  const std::vector<u8> deleted = editor.Blob();
  budget = 2;
  CHECK_FALSE(editor.undo.Undo());
  CHECK(editor.Blob() == deleted);
  CHECK(world.EntityCount() == 1u);
  CHECK(editor.undo.CanUndo());
  budget = 1000;
  editor.Undo();
  unchanged();
  CHECK(world.Get<Link>(editor.At(root)).target == editor.At(five[1]));

  // A rejected value keeps the old one, although the reader had already written part of it.
  std::vector<ComponentEdit> edits;
  for (const EditId id : five)
    edits.push_back({id, Read(editor, id, "test.flaky"), Json(R"({"value": 8})")});
  edits[3].after = Json(R"({"value": "eight"})");
  CHECK_FALSE(editor.undo.Execute(
      MakeSetComponentJson(editor.ctx, "test.flaky", "value", std::move(edits))));
  unchanged();
}

TEST_CASE("entity clipboard: copy, paste, undo and redo") {
  Editor editor;
  const EditId root = editor.Create("Root");
  const EditId child = editor.Create("Child", root);
  editor.selection.Set(root);

  EntityClipboard clipboard;
  REQUIRE_FALSE(clipboard.HasEntities());
  REQUIRE(clipboard.Copy(editor.ctx, editor.selection.Ids()));
  CHECK(clipboard.HasEntities());

  editor.Run(MakePasteEntities(editor.ctx, clipboard));
  CHECK(editor.World().EntityCount() == 4u);
  REQUIRE(editor.selection.Ids().size() == 1u);
  const EditId pasted = editor.selection.Primary();
  CHECK(pasted != root);
  CHECK(pasted != child);

  editor.Undo();
  CHECK(editor.World().EntityCount() == 2u);
  CHECK(editor.selection.Primary() == root);

  editor.Redo();
  CHECK(editor.World().EntityCount() == 4u);
  CHECK(editor.selection.Primary() == pasted);

  // Cut = copy + delete, then paste restores a fresh copy.
  editor.selection.Set(root);
  REQUIRE(clipboard.Copy(editor.ctx, editor.selection.Ids()));
  editor.Run(MakeDeleteEntities(editor.ctx, editor.selection.Ids()));
  CHECK(editor.World().EntityCount() == 2u);
  editor.Run(MakePasteEntities(editor.ctx, clipboard));
  CHECK(editor.World().EntityCount() == 4u);
}
