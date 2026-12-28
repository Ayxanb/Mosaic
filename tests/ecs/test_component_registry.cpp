#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include <mosaic/base/type_id.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/command_buffer.hpp>
#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/serialize/component_metadata.hpp>
#include <mosaic/serialize/world_serializer.hpp>
#include <mosaic/spatial/spatial_hash_3d.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>
#include <mosaic/platform/events.hpp>

using namespace mosaic;
using ecs::Entity;

/* Runtime component registry: registration/idempotence, type-erased ops,
 * hot-reload blob round-trip, and schema-migration tolerance (the contract that
 * makes game.dll hot reload safe). GPU-free. */

namespace core_hardening_ns {
u32 OtherStateId();
TypeId OtherStateType();
u32 OtherStateEvent();
void AddOtherState(ecs::World &world, ecs::Entity entity);
} /* namespace core_hardening_ns */

namespace {

struct TestPlayerComponent {
  f32 speed = 6.0f;
  f32 health = 100.0f;
  bool alive = true;
  glm::vec3 home = {0.0f, 0.0f, 0.0f};
  Entity mount;
  std::string title;
};

/* "Next version" of the same component: health removed, armor added, speed
 * changed type f32 -> i32 (must NOT be restored across the change). */
struct TestPlayerComponentV2 {
  i32 speed = 1;
  f32 armor = 5.0f;
  glm::vec3 home = {9.0f, 9.0f, 9.0f};
  std::string title = "default";
};

/* test_core_hardening.cpp has private types of the same names and other layouts. */
struct SameNameState {
  i32 hp = 7;
};
struct SameNameBadge {
  static constexpr ecs::StorageMode kStorageMode = ecs::StorageMode::Sparse;
  i32 rank = 9;
};

/* A nested struct used as a vector element (the P1.1b reflected-container
 * case). */
struct Waypoint {
  glm::vec3 pos{0.0f};
  f32 wait = 0.0f;
};

struct PatrolComponent {
  std::string name;
  std::vector<Waypoint> route;
  i32 laps = 1;
};

struct AssetHolderComponent {
  assets::AssetGuid icon;
};

struct EntityListComponent {
  std::vector<ecs::Entity> members;
};

/* A field named "warpath" would misclassify as Path under the old
   name-substring heuristic; REFLECT_FIELD_AS makes the intent explicit instead
   of guessed. */
struct PathFieldComponent {
  std::string sound_path;
  std::string warpath;
};

enum class TestAiStateV1 : u8 { Idle = 0, Patrol = 1, Chase = 2 };

enum class TestAiStateV2 : u32 { Chase = 100, Idle = 200, Patrol = 300 };

struct TestAiComponentV1 {
  TestAiStateV1 state = TestAiStateV1::Idle;
};

struct TestAiComponentV2 {
  TestAiStateV2 state = TestAiStateV2::Idle;
};

struct ListsComponent {
  std::vector<TestAiStateV2> states;
  std::vector<std::vector<i32>> tables;
};

struct DescribedFieldsComponent {
  f32 aim = 0.0f;
  glm::vec4 tint{1.0f};
  f32 plain = 0.0f;
};

} /* namespace */

REFLECT_ENUM(TestAiStateV1, Idle, Patrol, Chase)
REFLECT_ENUM(TestAiStateV2, Chase, Idle, Patrol)

REFLECT_BEGIN(TestPlayerComponent)
REFLECT_FIELD(speed)
REFLECT_FIELD(health)
REFLECT_FIELD(alive)
REFLECT_FIELD(home)
REFLECT_FIELD(mount)
REFLECT_FIELD(title)
REFLECT_END()

REFLECT_BEGIN(TestPlayerComponentV2)
REFLECT_FIELD(speed)
REFLECT_FIELD(armor)
REFLECT_FIELD(home)
REFLECT_FIELD(title)
REFLECT_END()

REFLECT_BEGIN(Waypoint)
REFLECT_FIELD(pos)
REFLECT_FIELD(wait)
REFLECT_END()

REFLECT_BEGIN(PatrolComponent)
REFLECT_FIELD(name)
REFLECT_FIELD(route)
REFLECT_FIELD(laps)
REFLECT_END()

REFLECT_BEGIN(ListsComponent)
REFLECT_FIELD(states)
REFLECT_FIELD(tables)
REFLECT_END()

REFLECT_BEGIN(AssetHolderComponent)
REFLECT_FIELD(icon)
REFLECT_END()

REFLECT_BEGIN(EntityListComponent)
REFLECT_FIELD(members)
REFLECT_END()

REFLECT_BEGIN(PathFieldComponent)
REFLECT_FIELD_AS(sound_path, Path)
REFLECT_FIELD(warpath)
REFLECT_END()

REFLECT_BEGIN(TestAiComponentV1)
REFLECT_FIELD(state)
REFLECT_END()

REFLECT_BEGIN(TestAiComponentV2)
REFLECT_FIELD(state)
REFLECT_END()

REFLECT_BEGIN(DescribedFieldsComponent)
REFLECT_FIELD_META(aim, .hint = FieldHint::Angle, .label = "Aim", .tooltip = "Turret heading",
                   .unit = "rad", .asset = "word", .min = -1.5, .max = 1.5, .step = 0.25)
REFLECT_FIELD_AS(tint, Color)
REFLECT_FIELD(plain)
REFLECT_END()

TEST_CASE("Registry: describe builds a field table from the REFLECT list") {
  const auto d = serialize::DescribeComponent<TestPlayerComponent>(
      "test.player", "Test Player", "Tests", serialize::kCompSnapshot);

  CHECK(d.stable_name == "test.player");
  CHECK(d.size == sizeof(TestPlayerComponent));
  REQUIRE(d.fields.size() == 6);
  CHECK(d.fields[0].name == "speed");
  CHECK(d.fields[0].type == serialize::ComponentFieldType::F32);
  CHECK(d.fields[2].type == serialize::ComponentFieldType::Bool);
  CHECK(d.fields[3].type == serialize::ComponentFieldType::Vec3);
  CHECK(d.fields[4].type == serialize::ComponentFieldType::EntityRef);
  CHECK(d.fields[5].type == serialize::ComponentFieldType::String);
  CHECK(d.schema_hash != 0);
}

TEST_CASE("Registry: a bare AssetGuid field reports AssetRef, not Blob") {
  const auto d = serialize::DescribeComponent<AssetHolderComponent>(
      "test.asset_holder", "Asset Holder", "Tests", serialize::kCompSnapshot);
  REQUIRE(d.fields.size() == 1);
  CHECK(d.fields[0].name == "icon");
  CHECK(d.fields[0].type == serialize::ComponentFieldType::AssetRef);
}

TEST_CASE("Registry: only REFLECT_FIELD_AS(field, Path) fields report Path") {
  const auto d = serialize::DescribeComponent<PathFieldComponent>(
      "test.path_field", "Path Field", "Tests", serialize::kCompSnapshot);
  REQUIRE(d.fields.size() == 2);
  CHECK(d.fields[0].name == "sound_path");
  CHECK(d.fields[0].type == serialize::ComponentFieldType::Path);
  /* "warpath" contains "path" as a substring but has no REFLECT_FIELD_AS
     override - stays String, proving classification is explicit, not
     name-guessed. */
  CHECK(d.fields[1].name == "warpath");
  CHECK(d.fields[1].type == serialize::ComponentFieldType::String);
}

TEST_CASE("Registry: field descriptors carry the metadata given to REFLECT_FIELD_META") {
  const auto d = serialize::DescribeComponent<DescribedFieldsComponent>(
      "test.described_fields", "Described Fields", "Tests", serialize::kCompSnapshot);
  REQUIRE(d.fields.size() == 3);

  const FieldMeta &aim = d.fields[0].meta;
  CHECK(aim.hint == FieldHint::Angle);
  CHECK(aim.label == "Aim");
  CHECK(aim.tooltip == "Turret heading");
  CHECK(aim.unit == "rad");
  CHECK(aim.asset == "word");
  CHECK(aim.min == -1.5);
  CHECK(aim.max == 1.5);
  CHECK(aim.step == 0.25);

  CHECK(d.fields[1].meta.hint == FieldHint::Color);

  const FieldMeta &plain = d.fields[2].meta;
  CHECK(plain.hint == FieldHint::None);
  CHECK(plain.label.empty());
  CHECK(plain.asset.empty());
  CHECK(std::isinf(plain.min));
  CHECK(std::isinf(plain.max));
}

TEST_CASE("Registry: a ForEachField visitor may take the hint alone") {
  std::vector<FieldHint> hints;
  DescribedFieldsComponent value;
  Reflect<DescribedFieldsComponent>::ForEachField(
      value, [&](const char *, auto &, FieldHint hint) { hints.push_back(hint); });
  CHECK(hints == std::vector{FieldHint::Angle, FieldHint::Color, FieldHint::None});
}

TEST_CASE("Registry: every listed enumerator can be written by the hash of its name") {
  const auto d = serialize::DescribeComponent<TestAiComponentV2>("test.ai_enum", "AI", "Tests",
                                                                 serialize::kCompSnapshot);
  REQUIRE(d.fields.size() == 1);
  const serialize::ComponentFieldDesc &state = d.fields[0];
  CHECK(state.enumerators == std::vector<std::string>{"Chase", "Idle", "Patrol"});

  TestAiComponentV2 value;
  std::vector<TestAiStateV2> written;
  for (const std::string &name : state.enumerators) {
    state.enum_from_hash(&value.state, serialize::ComponentNameHash(name));
    CHECK(state.enum_hash(&value.state) == serialize::ComponentNameHash(name));
    written.push_back(value.state);
  }
  CHECK(written == std::vector{TestAiStateV2::Chase, TestAiStateV2::Idle, TestAiStateV2::Patrol});

  const auto player = serialize::DescribeComponent<TestPlayerComponent>(
      "test.player_enum", "Player", "Tests", serialize::kCompSnapshot);
  CHECK(player.fields[0].enumerators.empty());
}

TEST_CASE("TypeRegistry: registering again refreshes in place and unregisters by module") {
  serialize::TypeRegistry types;
  {
    const ModuleScope scope(7u);
    REQUIRE(types.Register<TestPlayerComponent>("test.player", "Test Player", "Tests").has_value());
    REQUIRE(
        types.RegisterMigrator("test.player", 1u, 2u, [](JsonValue &) -> VoidResult { return {}; })
            .has_value());
  }
  const serialize::ComponentTypeDesc *found = types.Find("test.player");
  REQUIRE(found != nullptr);
  CHECK(found->owner_module == 7u);
  CHECK(types.FindById(ecs::ComponentIdFor<TestPlayerComponent>()) == found);

  {
    const ModuleScope scope(7u);
    REQUIRE(types.Register<TestPlayerComponent>("test.player", "Renamed", "Tests").has_value());
  }
  CHECK(types.Find("test.player") == found);
  CHECK(found->display_name == "Renamed");

  /* Unrelated registrations leave descriptor pointers alone. */
  {
    const ModuleScope scope(8u);
    REQUIRE(types.Register<PatrolComponent>("test.patrol", "Patrol", "Tests").has_value());
    REQUIRE(types.Register<AssetHolderComponent>("test.holder", "Holder", "Tests").has_value());
  }
  types.UnregisterModule(8u);
  CHECK(types.Find("test.patrol") == nullptr);
  CHECK(types.Find("test.player") == found);

  types.UnregisterModule(7u);
  CHECK(types.Find("test.player") == nullptr);
  JsonValue payload = JsonValue::Object();
  CHECK_FALSE(types.Migrators().Migrate("test.player", 1u, 2u, payload).has_value());
  CHECK(types.Find("transform") != nullptr);
}

TEST_CASE("Migrate leaves the document unchanged when a later step fails") {
  serialize::TypeRegistry types;
  REQUIRE(types
              .RegisterMigrator(
                  "test.doc", 1u, 2u,
                  [](JsonValue &j) -> VoidResult { return j.Set("half", JsonValue(i64{1})); })
              .has_value());
  REQUIRE(types
              .RegisterMigrator("test.doc", 2u, 3u,
                                [](JsonValue &) -> VoidResult {
                                  return std::unexpected(
                                      Error{ErrorCategory::ParseFailure, "broken step"});
                                })
              .has_value());
  JsonValue doc = JsonValue::Object();
  CHECK_FALSE(types.Migrators().Migrate("test.doc", 1u, 3u, doc).has_value());
  CHECK_FALSE(doc.View().Contains("half"));
}

TEST_CASE("TypeRegistry: rejects unnamed, unversioned and doubly named components") {
  serialize::TypeRegistry types;
  CHECK_FALSE(types.Register<TestPlayerComponent>("", "Player", "Tests").has_value());
  CHECK_FALSE(types.Register<ecs::NameComponent>("test.name", "Name", "Tests").has_value());

  auto unversioned =
      serialize::DescribeComponent<TestPlayerComponent>("test.player", "Player", "Tests", 0u);
  unversioned.schema_version = 0u;
  CHECK_FALSE(types.Register(std::move(unversioned)).has_value());
}

TEST_CASE(
    "TypeRegistry: ReadComponent migrates, patches in order, and reports missing JSON forms") {
  serialize::TypeRegistry types;
  auto desc = serialize::DescribeComponent<TestAiComponentV1>("test.ai", "AI", "Tests", 0u);
  desc.schema_version = 2u;
  REQUIRE(types.Register(std::move(desc)).has_value());
  REQUIRE(types
              .RegisterMigrator(
                  "test.ai", 1u, 2u,
                  [](JsonValue &j) -> VoidResult { return j.Set("state", JsonValue("Patrol")); })
              .has_value());
  ecs::World world;
  const Entity e = world.Create();

  const auto entry = JsonValue::Parse(R"({"version": 1, "data": {}})");
  REQUIRE(entry.has_value());
  const Result<u32> migrated = types.ReadComponent(world, e, "test.ai", entry->View());
  REQUIRE(migrated.has_value());
  CHECK(*migrated == 1u);
  CHECK(world.Get<TestAiComponentV1>(e).state == TestAiStateV1::Patrol);

  const auto first = JsonValue::Parse(R"({"state": "Idle"})");
  const auto second = JsonValue::Parse(R"({"state": "Chase"})");
  REQUIRE(first.has_value());
  REQUIRE(second.has_value());
  const JsonView patches[] = {first->View(), second->View()};
  REQUIRE(types.ReadComponent(world, e, "test.ai", entry->View(), patches).has_value());
  CHECK(world.Get<TestAiComponentV1>(e).state == TestAiStateV1::Chase);

  REQUIRE(types.Register<EntityListComponent>("test.list", "List", "Tests").has_value());
  CHECK_FALSE(types.Find("test.list")->read_json);
  CHECK_FALSE(types.ReadComponent(world, e, "test.list", entry->View()).has_value());
  CHECK_FALSE(types.ReadComponent(world, e, "test.unknown", entry->View()).has_value());
}

TEST_CASE("Component JSON leaves entity references alone") {
  serialize::TypeRegistry types;
  REQUIRE(types.Register<TestPlayerComponent>("test.player", "Player", "Tests").has_value());
  const serialize::ComponentTypeDesc *type = types.Find("test.player");
  REQUIRE(type->write_json);

  ecs::World world;
  const Entity mount = world.Create();
  const Entity e = world.Create();
  world.Add<TestPlayerComponent>(e).mount = mount;
  const auto written = type->write_json(world, e);
  REQUIRE(written.has_value());
  CHECK(written->View().Contains("speed"));
  CHECK_FALSE(written->View().Contains("mount"));

  const auto edited = JsonValue::Parse(R"({"speed": 0.5})");
  REQUIRE(edited.has_value());
  REQUIRE(types.ReadComponent(world, e, "test.player", edited->View()).has_value());
  CHECK(world.Get<TestPlayerComponent>(e).speed == 0.5f);
  CHECK(world.Get<TestPlayerComponent>(e).mount == mount);

  /* An index means nothing without the document it is in. */
  const auto linked = JsonValue::Parse(R"({"mount": 0})");
  REQUIRE(linked.has_value());
  CHECK_FALSE(types.ReadComponent(world, e, "test.player", linked->View()).has_value());
  std::vector<serialize::TypeRegistry::EntityReference> references;
  REQUIRE(
      types.ReadComponent(world, e, "test.player", linked->View(), {}, &references).has_value());
  REQUIRE(references.size() == 1u);
  CHECK(references[0].owner == e);
  CHECK(references[0].field->name == "mount");
}

TEST_CASE("Reading a transform replaces the one that is there") {
  const serialize::TypeRegistry types;
  ecs::World world;
  const Entity e = world.Create();
  auto &transform = ecs::AddTransform(world, e);
  transform.position = {1.0f, 2.0f, 3.0f};
  transform.scale = glm::vec3(2.0f);
  transform.dirty = false;

  const auto entry = JsonValue::Parse(R"({"position": [4, 5, 6]})");
  REQUIRE(entry.has_value());
  REQUIRE(types.ReadComponent(world, e, "transform", entry->View()).has_value());
  const auto &read = world.Get<ecs::TransformComponent>(e);
  CHECK(read.position == glm::vec3(4.0f, 5.0f, 6.0f));
  CHECK(read.scale == glm::vec3(1.0f));
  CHECK(read.dirty);
}

TEST_CASE("Registry: type-erased ops add/get/has/remove work through Scene") {
  ecs::World s;
  const Entity e = s.Create();

  const auto d = serialize::DescribeComponent<TestPlayerComponent>(
      "test.player.ops", "Test Player", "Tests", serialize::kCompSnapshot);

  CHECK_FALSE(d.has(s, e));
  auto *p = static_cast<TestPlayerComponent *>(d.add(s, e));
  REQUIRE(p != nullptr);
  CHECK(d.has(s, e));
  CHECK(d.get(s, e) == p);
  d.remove(s, e);
  CHECK_FALSE(d.has(s, e));
  CHECK(d.get(s, e) == nullptr);
}

TEST_CASE("Registry: blob save/load round-trips full state in the same scene") {
  ecs::World s;
  const Entity horse = s.Create();
  const Entity a = s.Create();
  const Entity b = s.Create();

  const auto d = serialize::DescribeComponent<TestPlayerComponent>(
      "test.player.blob", "Test Player", "Tests", serialize::kCompSnapshot);

  auto &ca = s.Add<TestPlayerComponent>(a);
  ca.speed = 12.5f;
  ca.health = 37.0f;
  ca.alive = false;
  ca.home = {1.0f, 2.0f, 3.0f};
  ca.mount = horse;
  ca.title = "captain";
  auto &cb = s.Add<TestPlayerComponent>(b);
  cb.speed = 1.0f;
  cb.title = ""; /* empty string round-trip */

  std::vector<u8> blob;
  serialize::SaveComponentsToBlob(s, d, blob);
  REQUIRE(!blob.empty());

  /* Simulate the reload teardown: destroy the type's storage entirely. */
  s.ResetComponent(d.type_id);
  CHECK_FALSE(d.has(s, a));

  CHECK(serialize::LoadComponentsFromBlob(s, d, blob) == 2);

  const auto *ra = static_cast<const TestPlayerComponent *>(d.get(s, a));
  REQUIRE(ra != nullptr);
  CHECK(ra->speed == doctest::Approx(12.5f));
  CHECK(ra->health == doctest::Approx(37.0f));
  CHECK_FALSE(ra->alive);
  CHECK(ra->home.z == doctest::Approx(3.0f));
  CHECK(ra->mount == horse);
  CHECK(ra->title == "captain");

  const auto *rb = static_cast<const TestPlayerComponent *>(d.get(s, b));
  REQUIRE(rb != nullptr);
  CHECK(rb->speed == doctest::Approx(1.0f));
  CHECK(rb->title.empty());
}

TEST_CASE("Registry: blob load degrades gracefully across a schema change") {
  ecs::World s;
  const Entity e = s.Create();

  const auto d1 = serialize::DescribeComponent<TestPlayerComponent>(
      "test.player.mig", "Test Player", "Tests", serialize::kCompSnapshot);

  auto &c = s.Add<TestPlayerComponent>(e);
  c.speed = 42.0f;             /* type changes f32->i32 in V2: must NOT carry over */
  c.health = 55.0f;            /* removed in V2: dropped */
  c.home = {4.0f, 5.0f, 6.0f}; /* survives */
  c.title = "veteran";         /* survives */

  std::vector<u8> blob;
  serialize::SaveComponentsToBlob(s, d1, blob);
  s.ResetComponent(d1.type_id);

  /* "Reloaded" module registers the edited struct under a new field table. */
  const auto d2 = serialize::DescribeComponent<TestPlayerComponentV2>(
      "test.player.mig", "Test Player", "Tests", serialize::kCompSnapshot);

  CHECK(serialize::LoadComponentsFromBlob(s, d2, blob) == 1);

  const auto *r = static_cast<const TestPlayerComponentV2 *>(d2.get(s, e));
  REQUIRE(r != nullptr);
  CHECK(r->speed == 1);                      /* type mismatch -> default   */
  CHECK(r->armor == doctest::Approx(5.0f));  /* new field -> default       */
  CHECK(r->home.y == doctest::Approx(5.0f)); /* matching field -> restored */
  CHECK(r->title == "veteran");
}

TEST_CASE("Registry: blob round-trips a std::vector<struct> field") {
  ecs::World s;
  const Entity e = s.Create();

  const auto d = serialize::DescribeComponent<PatrolComponent>("test.patrol", "Patrol", "Tests",
                                                               serialize::kCompSnapshot);

  /* The vector field is described as Array, with codec accessors set. */
  REQUIRE(d.fields.size() == 3);
  CHECK(d.fields[1].name == "route");
  CHECK(d.fields[1].type == serialize::ComponentFieldType::Array);

  auto &p = s.Add<PatrolComponent>(e);
  p.name = "guard";
  p.laps = 3;
  p.route.push_back({glm::vec3(1.0f, 2.0f, 3.0f), 0.5f});
  p.route.push_back({glm::vec3(4.0f, 5.0f, 6.0f), 1.5f});

  std::vector<u8> blob;
  serialize::SaveComponentsToBlob(s, d, blob);
  REQUIRE(!blob.empty());

  s.ResetComponent(d.type_id); /* simulate reload teardown */
  CHECK(serialize::LoadComponentsFromBlob(s, d, blob) == 1);

  const auto *r = static_cast<const PatrolComponent *>(d.get(s, e));
  REQUIRE(r != nullptr);
  CHECK(r->name == "guard");
  CHECK(r->laps == 3);
  REQUIRE(r->route.size() == 2);
  CHECK(r->route[0].pos.x == doctest::Approx(1.0f));
  CHECK(r->route[0].wait == doctest::Approx(0.5f));
  CHECK(r->route[1].pos.z == doctest::Approx(6.0f));
  CHECK(r->route[1].wait == doctest::Approx(1.5f));
}

TEST_CASE("Registry: empty std::vector field round-trips as empty") {
  ecs::World s;
  const Entity e = s.Create();
  const auto d = serialize::DescribeComponent<PatrolComponent>("test.patrol.empty", "Patrol",
                                                               "Tests", serialize::kCompSnapshot);

  auto &p = s.Add<PatrolComponent>(e);
  p.name = "lonely";
  /* route left empty */

  std::vector<u8> blob;
  serialize::SaveComponentsToBlob(s, d, blob);
  s.ResetComponent(d.type_id);
  CHECK(serialize::LoadComponentsFromBlob(s, d, blob) == 1);

  const auto *r = static_cast<const PatrolComponent *>(d.get(s, e));
  REQUIRE(r != nullptr);
  CHECK(r->name == "lonely");
  CHECK(r->route.empty());
}

TEST_CASE("TypeRegistry: core components are built in and owned by the engine") {
  const ModuleScope module_scope(9u);
  const serialize::TypeRegistry types;
  const auto *tr = types.Find("transform");
  REQUIRE(tr != nullptr);
  CHECK(mosaic::IsPermanentModule(tr->owner_module));
  CHECK(!tr->fields.empty());
  CHECK(types.FindRelation("mosaic.core.child_of") != nullptr);
}

TEST_CASE("Registry: enum fields round-trip by name hash across reordering") {
  ecs::World s;
  const Entity e = s.Create();

  const auto d1 = serialize::DescribeComponent<TestAiComponentV1>(
      "test.ai_state", "AI State", "Tests", serialize::kCompSnapshot);
  REQUIRE(d1.fields.size() == 1);
  CHECK(d1.fields[0].type == serialize::ComponentFieldType::Enum);
  CHECK(d1.fields[0].enum_hash != nullptr);
  CHECK(d1.fields[0].enum_from_hash != nullptr);

  auto &c = s.Add<TestAiComponentV1>(e);
  c.state = TestAiStateV1::Chase;

  /* Saving must use read-only access and leave change ticks untouched. */
  const u32 tick_before_save = s.CurrentTick();
  s.AdvanceTick();

  std::vector<u8> blob;
  serialize::SaveComponentsToBlob(s, d1, blob);
  REQUIRE(!blob.empty());
  CHECK_FALSE(s.IsChanged<TestAiComponentV1>(e, tick_before_save));

  /* Same-version round-trip. */
  s.ResetComponent(d1.type_id);
  CHECK(serialize::LoadComponentsFromBlob(s, d1, blob) == 1);
  const auto *r1 = static_cast<const TestAiComponentV1 *>(d1.get_const(s, e));
  REQUIRE(r1 != nullptr);
  CHECK(r1->state == TestAiStateV1::Chase);

  /* Cross-version load where enumerator order and underlying width changed. */
  s.ResetComponent(d1.type_id);
  const auto d2 = serialize::DescribeComponent<TestAiComponentV2>(
      "test.ai_state", "AI State", "Tests", serialize::kCompSnapshot);
  CHECK(serialize::LoadComponentsFromBlob(s, d2, blob) == 1);
  const auto *r2 = static_cast<const TestAiComponentV2 *>(d2.get_const(s, e));
  REQUIRE(r2 != nullptr);
  CHECK(r2->state == TestAiStateV2::Chase);
}

/* WorldSerializer, ECS ergonomics, Hierarchy, SpatialHash */

namespace {

struct TestEscortSlot {
  Entity escort;
  f32 offset = 0.0f;
};

struct TestEscortListComponent {
  std::vector<TestEscortSlot> slots;
  u32 formation_id = 0u;
};

struct TestSparseBadge {
  static constexpr ecs::StorageMode kStorageMode = ecs::StorageMode::Sparse;
  u32 rank = 0u;
};

struct TestMigratedV1 {
  f32 power = 10.0f;
};

struct TestMigratedV2 {
  f32 power = 10.0f;
  f32 bonus = 0.0f;
};

} /* namespace */

REFLECT_BEGIN(TestEscortSlot)
REFLECT_FIELD(escort)
REFLECT_FIELD(offset)
REFLECT_END()

REFLECT_BEGIN(TestEscortListComponent)
REFLECT_FIELD(slots)
REFLECT_FIELD(formation_id)
REFLECT_END()

REFLECT_BEGIN(TestMigratedV1)
REFLECT_FIELD(power)
REFLECT_END()

REFLECT_BEGIN(TestMigratedV2)
REFLECT_FIELD(power)
REFLECT_FIELD(bonus)
REFLECT_END()

TEST_CASE(
    "WorldSerializer: round-trip remaps EntityRef, nested vectors, Transform, and Hierarchy") {
  serialize::TypeRegistry reg;
  REQUIRE(reg.Register(serialize::DescribeComponent<TestPlayerComponent>(
                           "test.ws.player", "Player", "Tests", serialize::kCompSnapshot))
              .has_value());
  REQUIRE(reg.Register(serialize::DescribeComponent<TestEscortListComponent>(
                           "test.ws.escorts", "Escorts", "Tests", serialize::kCompSnapshot))
              .has_value());

  ecs::World src;
  /* Create and destroy churn entities so source Entity indices and versions
     do NOT match fresh destination World indices (0, 1, 2...). */
  const Entity churn_a = src.Create();
  const Entity churn_b = src.Create();
  src.Destroy(churn_a);
  src.Destroy(churn_b);
  const Entity dead_target = src.Create();

  const Entity parent = src.Create();
  const Entity child = src.Create();
  const Entity mount = src.Create();
  src.Destroy(dead_target);

  auto &pt = src.Add<ecs::TransformComponent>(parent);
  pt.position = {10.0f, 2.0f, -3.0f};
  pt.dirty = false;
  auto &ct = src.Add<ecs::TransformComponent>(child);
  ct.position = {1.0f, 0.5f, 0.0f};
  ct.dirty = false;
  world::SetParent(src, child, parent);

  auto &p = src.Add<TestPlayerComponent>(parent);
  p.speed = 9.5f;
  p.health = 77.0f;
  p.alive = true;
  p.home = {3.0f, 4.0f, 5.0f};
  p.mount = mount;
  p.title = "Commander";

  auto &escorts = src.Add<TestEscortListComponent>(parent);
  escorts.formation_id = 42u;
  escorts.slots.push_back(TestEscortSlot{child, 2.5f});
  escorts.slots.push_back(TestEscortSlot{dead_target, -1.0f});

  auto &mount_player = src.Add<TestPlayerComponent>(mount);
  mount_player.title = "Steed";
  mount_player.mount = dead_target;

  std::vector<u8> blob;
  serialize::SaveWorldToBlob(src, reg, blob);
  REQUIRE_FALSE(blob.empty());

  /* Load into a completely fresh World instance. */
  ecs::World dst;
  const auto load_res = serialize::LoadWorldFromBlob(dst, reg, blob);
  REQUIRE(load_res.has_value());
  const serialize::WorldLoadSummary summary = load_res.value();
  CHECK(summary.entity_count == 3u);
  CHECK(summary.component_records_loaded >= 6u);
  CHECK(summary.migrations_applied == 0u);
  CHECK(summary.component_types_skipped == 0u);

  Entity dst_parent;
  Entity dst_mount;
  for (auto [e, tp] : dst.View<TestPlayerComponent>()) {
    if (tp.title == "Commander")
      dst_parent = e;
    else if (tp.title == "Steed")
      dst_mount = e;
  }
  REQUIRE(dst.IsValid(dst_parent));
  REQUIRE(dst.IsValid(dst_mount));

  /* Top-level EntityRef remapped to dst_mount; dead target became Invalid. */
  const auto &dp = dst.Get<TestPlayerComponent>(dst_parent);
  CHECK(dp.speed == doctest::Approx(9.5f));
  CHECK(dp.health == doctest::Approx(77.0f));
  CHECK(dp.mount == dst_mount);
  CHECK_FALSE(dst.Get<TestPlayerComponent>(dst_mount).mount.IsValid());

  /* Nested Entity inside std::vector<TestEscortSlot> remapped cleanly. */
  REQUIRE(dst.Has<TestEscortListComponent>(dst_parent));
  const auto &de = dst.Get<TestEscortListComponent>(dst_parent);
  CHECK(de.formation_id == 42u);
  REQUIRE(de.slots.size() == 2u);
  const Entity dst_child = de.slots[0].escort;
  REQUIRE(dst.IsValid(dst_child));
  CHECK(dst_child != dst_parent);
  CHECK(dst_child != dst_mount);
  CHECK(de.slots[0].offset == doctest::Approx(2.5f));
  CHECK_FALSE(de.slots[1].escort.IsValid());

  /* TransformComponent automatically attaches WorldTransformComponent and sets
     dirty = true even though source had dirty == false. */
  REQUIRE(dst.Has<ecs::TransformComponent>(dst_parent));
  REQUIRE(dst.Has<ecs::WorldTransformComponent>(dst_parent));
  CHECK(dst.Get<ecs::TransformComponent>(dst_parent).dirty);
  CHECK(dst.Get<ecs::TransformComponent>(dst_parent).position.x == doctest::Approx(10.0f));

  REQUIRE(dst.Has<ecs::TransformComponent>(dst_child));
  REQUIRE(dst.Has<ecs::WorldTransformComponent>(dst_child));
  CHECK(dst.Get<ecs::TransformComponent>(dst_child).dirty);

  /* Hierarchy links and ecs::ChildOf relation are restored. */
  REQUIRE(dst.Has<ecs::HierarchyComponent>(dst_child));
  CHECK(dst.Get<ecs::HierarchyComponent>(dst_child).parent == dst_parent);
  CHECK(dst.Get<ecs::HierarchyComponent>(dst_parent).first_child == dst_child);
  CHECK(dst.HasRelation<ecs::ChildOf>(dst_child, dst_parent));
}

TEST_CASE("WorldSerializer: rejects corrupt magic, checksum, version, and truncated blobs") {
  serialize::TypeRegistry reg;
  REQUIRE(reg.Register(serialize::DescribeComponent<TestPlayerComponent>(
                           "test.ws.err.player", "Player", "Tests", serialize::kCompSnapshot))
              .has_value());

  ecs::World src;
  const Entity e = src.Create();
  src.Add<TestPlayerComponent>(e).title = "Safe";

  std::vector<u8> blob;
  serialize::SaveWorldToBlob(src, reg, blob);
  REQUIRE(blob.size() > 32u);

  {
    std::vector<u8> bad_magic = blob;
    bad_magic[0] = 'X';
    ecs::World dst;
    CHECK_FALSE(serialize::LoadWorldFromBlob(dst, reg, bad_magic).has_value());
    CHECK(dst.EntityCount() == 0u);
  }
  {
    std::vector<u8> bad_crc = blob;
    bad_crc.back() ^= 0xFFu;
    ecs::World dst;
    CHECK_FALSE(serialize::LoadWorldFromBlob(dst, reg, bad_crc).has_value());
    CHECK(dst.EntityCount() == 0u);
  }
  {
    std::vector<u8> truncated(blob.begin(), blob.begin() + 16);
    ecs::World dst;
    CHECK_FALSE(serialize::LoadWorldFromBlob(dst, reg, truncated).has_value());
    CHECK(dst.EntityCount() == 0u);
  }
  {
    std::vector<u8> future_ver = blob;
    future_ver[4] = 99u;
    ecs::World dst;
    CHECK_FALSE(serialize::LoadWorldFromBlob(dst, reg, future_ver).has_value());
    CHECK(dst.EntityCount() == 0u);
  }
}

TEST_CASE("WorldSerializer: applies SchemaMigratorRegistry hooks on older schema versions") {
  serialize::TypeRegistry v1_reg;
  auto d1 = serialize::DescribeComponent<TestMigratedV1>("test.ws.migrated", "Migrated", "Tests",
                                                         serialize::kCompSnapshot);
  d1.schema_version = 1u;
  REQUIRE(v1_reg.Register(std::move(d1)).has_value());

  ecs::World src;
  const Entity e = src.Create();
  src.Add<TestMigratedV1>(e).power = 25.0f;

  std::vector<u8> blob;
  serialize::SaveWorldToBlob(src, v1_reg, blob);

  serialize::TypeRegistry v2_reg;
  auto d2 = serialize::DescribeComponent<TestMigratedV2>("test.ws.migrated", "Migrated", "Tests",
                                                         serialize::kCompSnapshot);
  d2.schema_version = 2u;
  REQUIRE(v2_reg.Register(std::move(d2)).has_value());
  REQUIRE(
      v2_reg.RegisterMigrator("test.ws.migrated", 1u, 2u, [](mosaic::JsonValue &j) -> Result<void> {
        const f64 p = j.Find("power").value_or(mosaic::JsonView{}).AsF64().value_or(0.0);
        return j.Set("bonus", mosaic::JsonValue(p * 2.0));
      }));

  ecs::World dst;
  const auto res = serialize::LoadWorldFromBlob(dst, v2_reg, blob);
  REQUIRE(res.has_value());
  CHECK(res.value().entity_count == 1u);
  CHECK(res.value().migrations_applied == 1u);

  u32 found = 0u;
  for (auto [ent, m] : dst.View<TestMigratedV2>()) {
    (void)ent;
    CHECK(m.power == doctest::Approx(25.0f));
    CHECK(m.bonus == doctest::Approx(50.0f));
    ++found;
  }
  CHECK(found == 1u);
}

TEST_CASE("ECS Ergonomics: World::Set upsert and CommandBuffer::CreateDeferred + Set") {
  ecs::World world;
  const Entity e = world.Create();

  /* World::Set adds when absent and replaces in place when present. */
  world.AdvanceTick();
  auto &t1 = world.Set<ecs::TransformComponent>(e);
  t1.position = {1.0f, 2.0f, 3.0f};
  REQUIRE(world.Has<ecs::TransformComponent>(e));
  CHECK(world.Get<ecs::TransformComponent>(e).position.x == doctest::Approx(1.0f));

  const u32 tick_after_add = world.CurrentTick();
  world.AdvanceTick();
  ecs::TransformComponent replacement;
  replacement.position = {7.0f, 8.0f, 9.0f};
  world.Set<ecs::TransformComponent>(e, replacement);
  CHECK(world.Get<ecs::TransformComponent>(e).position.x == doctest::Approx(7.0f));
  CHECK(world.CurrentTick() > tick_after_add);

  /* Sparse component upsert via World::Set. */
  world.Set<TestSparseBadge>(e, TestSparseBadge{3u});
  REQUIRE(world.Has<TestSparseBadge>(e));
  CHECK(world.Get<TestSparseBadge>(e).rank == 3u);
  world.Set<TestSparseBadge>(e, TestSparseBadge{9u});
  CHECK(world.Get<TestSparseBadge>(e).rank == 9u);

  /* CommandBuffer::CreateDeferred + Set + AddRelation in a single Flush(). */
  ecs::CommandBuffer cmd;
  const ecs::DeferredEntity dp = cmd.CreateDeferred();
  const ecs::DeferredEntity dc = cmd.CreateDeferred();
  cmd.Set<TestPlayerComponent>(dp, TestPlayerComponent{.speed = 12.0f, .title = "DeferredParent"});
  cmd.Add<TestPlayerComponent>(dc, TestPlayerComponent{.speed = 4.0f, .title = "DeferredChild"});
  cmd.AddRelation<ecs::ChildOf>(dc, dp);

  /* A cleared module's CreateDeferred must not leak entities into World. */
  const u16 transient_mod = 777u;
  {
    const ModuleScope mod_scope(transient_mod);
    const ecs::DeferredEntity leaked = cmd.CreateDeferred();
    cmd.Set<TestPlayerComponent>(leaked, TestPlayerComponent{.title = "ShouldBeCleared"});
  }
  cmd.ClearForModule(transient_mod);

  const u64 before_count = world.EntityCount();
  cmd.Flush(world);
  CHECK(world.EntityCount() == before_count + 2u);

  Entity resolved_p;
  Entity resolved_c;
  for (auto [ent, tp] : world.View<TestPlayerComponent>()) {
    if (tp.title == "DeferredParent")
      resolved_p = ent;
    else if (tp.title == "DeferredChild")
      resolved_c = ent;
    CHECK(tp.title != "ShouldBeCleared");
  }
  REQUIRE(world.IsValid(resolved_p));
  REQUIRE(world.IsValid(resolved_c));
  CHECK(world.Get<TestPlayerComponent>(resolved_p).speed == doctest::Approx(12.0f));
  CHECK(world.HasRelation<ecs::ChildOf>(resolved_c, resolved_p));
}

TEST_CASE("WorldHierarchy: parent destruction and HierarchyComponent removal dirty orphans") {
  ecs::World world;
  const Entity parent = world.Create();
  const Entity child = world.Create();
  world.Add<ecs::TransformComponent>(parent).position = {5.0f, 0.0f, 0.0f};
  world.Add<ecs::WorldTransformComponent>(parent);
  world.Add<ecs::TransformComponent>(child).position = {1.0f, 0.0f, 0.0f};
  world.Add<ecs::WorldTransformComponent>(child);
  world::SetParent(world, child, parent);

  world::UpdateTransforms(world, 1u);
  REQUIRE_FALSE(world.Get<ecs::TransformComponent>(child).dirty);

  /* Destroying parent must unlink child and mark child's TransformComponent dirty. */
  world.Destroy(parent);
  CHECK(world.Get<ecs::TransformComponent>(child).dirty);
  CHECK_FALSE(world.Get<ecs::HierarchyComponent>(child).parent.IsValid());

  /* Removing HierarchyComponent directly must unlink all children and mark them dirty. */
  const Entity p2 = world.Create();
  const Entity c1 = world.Create();
  const Entity c2 = world.Create();
  world.Add<ecs::TransformComponent>(p2).position = {2.0f, 0.0f, 0.0f};
  world.Add<ecs::WorldTransformComponent>(p2);
  world.Add<ecs::TransformComponent>(c1).position = {1.0f, 0.0f, 0.0f};
  world.Add<ecs::WorldTransformComponent>(c1);
  world.Add<ecs::TransformComponent>(c2).position = {3.0f, 0.0f, 0.0f};
  world.Add<ecs::WorldTransformComponent>(c2);
  world::SetParent(world, c1, p2);
  world::SetParent(world, c2, p2);

  world::UpdateTransforms(world, 2u);
  REQUIRE_FALSE(world.Get<ecs::TransformComponent>(c1).dirty);
  REQUIRE_FALSE(world.Get<ecs::TransformComponent>(c2).dirty);

  world.Remove<ecs::HierarchyComponent>(p2);
  CHECK(world.Get<ecs::TransformComponent>(c1).dirty);
  CHECK(world.Get<ecs::TransformComponent>(c2).dirty);
  CHECK_FALSE(world.Get<ecs::HierarchyComponent>(c1).parent.IsValid());
  CHECK_FALSE(world.Get<ecs::HierarchyComponent>(c2).parent.IsValid());
  CHECK_FALSE(world.Get<ecs::HierarchyComponent>(c1).next_sibling.IsValid());
  CHECK_FALSE(world.Get<ecs::HierarchyComponent>(c2).next_sibling.IsValid());
}

TEST_CASE(
    "SpatialHash3D: active bounds shrink on removal and QueryNearest/KNearest filter layers") {
  spatial::SpatialHash3DConfig cfg;
  cfg.cell_size = 4.0f;
  spatial::SpatialHash3D grid(cfg);

  const auto box_at = [](glm::vec3 p, f32 half = 0.25f) {
    return world::AABB{p - glm::vec3(half), p + glm::vec3(half)};
  };

  grid.Insert(1u, box_at({1.0f, 0.0f, 0.0f}), 0x1u);
  grid.Insert(2u, box_at({100.0f, 0.0f, 0.0f}), 0x2u);
  REQUIRE(grid.HasActiveBounds());
  CHECK(grid.MinActiveCell().x == 0);
  CHECK(grid.MaxActiveCell().x == 25);

  /* Removing the far boundary entry must shrink active cell bounds. */
  REQUIRE(grid.Remove(2u));
  REQUIRE(grid.HasActiveBounds());
  CHECK(grid.MinActiveCell().x == 0);
  CHECK(grid.MaxActiveCell().x == 0);

  /* Layer-filtered nearest and k-nearest queries. */
  grid.Insert(10u, box_at({2.0f, 0.0f, 0.0f}), 0x1u);
  grid.Insert(20u, box_at({5.0f, 0.0f, 0.0f}), 0x2u);
  grid.Insert(30u, box_at({8.0f, 0.0f, 0.0f}), 0x3u);
  grid.Insert(40u, box_at({15.0f, 0.0f, 0.0f}), 0x2u);

  const auto nearest_layer2 = grid.QueryNearest({0.0f, 0.0f, 0.0f}, 20.0f, 0x2u);
  REQUIRE(nearest_layer2.has_value());
  CHECK(nearest_layer2->id == 20u);

  std::vector<spatial::NearestHit> hits;
  grid.QueryKNearest({0.0f, 0.0f, 0.0f}, 2u, 20.0f, hits, 0x2u);
  REQUIRE(hits.size() == 2u);
  CHECK(hits[0].id == 20u);
  CHECK(hits[1].id == 30u);
  CHECK(hits[0].distance_sq < hits[1].distance_sq);

  /* Tight max_radius excludes farther hits. */
  hits.clear();
  grid.QueryKNearest({0.0f, 0.0f, 0.0f}, 4u, 6.0f, hits, 0x2u);
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0].id == 20u);

  /* Removing all items clears active bounds. */
  grid.Clear();
  CHECK_FALSE(grid.HasActiveBounds());
}

TEST_CASE("Registry: list fields tell what a new element looks like") {
  const auto patrol =
      serialize::DescribeComponent<PatrolComponent>("test.patrol_element", "Patrol", "Tests", 0u);
  const serialize::ComponentFieldDesc *route = patrol.FindField("route");
  REQUIRE(route != nullptr);
  REQUIRE(route->default_element != nullptr);
  const Result<JsonValue> waypoint = route->default_element();
  REQUIRE(waypoint.has_value());
  CHECK(waypoint->Find("pos")->Size() == 3u);
  CHECK(waypoint->Find("wait").has_value());
  CHECK(patrol.FindField("name")->default_element == nullptr);

  const auto lists =
      serialize::DescribeComponent<ListsComponent>("test.lists", "Lists", "Tests", 0u);
  const serialize::ComponentFieldDesc *states = lists.FindField("states");
  CHECK(states->enumerators == std::vector<std::string>{"Chase", "Idle", "Patrol"});
  const Result<JsonValue> state = states->default_element();
  REQUIRE(state.has_value());
  CHECK(std::ranges::find(states->enumerators, *state->View().AsString()) !=
        states->enumerators.end());
  const Result<JsonValue> table = lists.FindField("tables")->default_element();
  REQUIRE(table.has_value());
  CHECK(table->Size() == 0u);

  const auto members =
      serialize::DescribeComponent<EntityListComponent>("test.members", "Members", "Tests", 0u);
  CHECK_FALSE(members.fields[0].default_element().has_value());
}

namespace {
struct EnvelopeLikeComponent {
  std::string data;
  u32 version = 0u;
};
} // namespace

REFLECT_BEGIN(EnvelopeLikeComponent)
REFLECT_FIELD(data)
REFLECT_FIELD(version)
REFLECT_END()

TEST_CASE("TypeRegistry: unwrapped components with data and version fields decode cleanly") {
  serialize::TypeRegistry types;
  REQUIRE(types
              .Register<EnvelopeLikeComponent>("test.envelope_like", "EnvelopeLike", "Tests",
                                               serialize::kCompReflectSerialize)
              .has_value());
  ecs::World world;
  const ecs::Entity e = world.Create();
  const auto raw = JsonValue::Parse(R"({"data": "hello", "version": 42})");
  REQUIRE(raw.has_value());
  const auto res = types.ReadComponent(world, e, "test.envelope_like", raw->View(), {});
  REQUIRE(res.has_value());
  REQUIRE(world.Has<EnvelopeLikeComponent>(e));
  CHECK(world.Get<EnvelopeLikeComponent>(e).data == "hello");
  CHECK(world.Get<EnvelopeLikeComponent>(e).version == 42u);
}

TEST_CASE("CommandBuffer: a deferred entity's components precede other workers' commands on it") {
  ecs::World world;
  const Entity bystander = world.Create();
  ecs::CommandBuffer cmd;

  /* A thread outside the job system records into the last stream, so this thread's commands on the
     entity replay first unless creation is committed ahead of every stream. */
  REQUIRE(jobsystem::GetCurrentWorkerIndex() != U32_MAX);
  ecs::DeferredEntity made;
  std::thread([&] { made = cmd.CreateDeferred(Waypoint{.pos = {1.0f, 2.0f, 3.0f}}); }).join();
  cmd.Add<TestPlayerComponent>(made, TestPlayerComponent{.title = "Added"});
  cmd.Set<TestSparseBadge>(made, TestSparseBadge{4u});
  cmd.Flush(world);

  CHECK(world.EntityCount() == 2u);
  CHECK(world.IsValid(bystander));
  u32 found = 0u;
  for (auto [entity, waypoint, player] : world.View<Waypoint, TestPlayerComponent>()) {
    CHECK(waypoint.pos.y == 2.0f);
    CHECK(player.title == "Added");
    REQUIRE(world.Has<TestSparseBadge>(entity));
    CHECK(world.Get<TestSparseBadge>(entity).rank == 4u);
    ++found;
  }
  CHECK(found == 1u);
}

TEST_CASE("ECS: private types with the same name in two files are different components") {
  CHECK(ecs::ComponentIdFor<SameNameState>() != core_hardening_ns::OtherStateId());
  CHECK(TypeIdOf<SameNameState>() != core_hardening_ns::OtherStateType());
  CHECK(events::EventTypeID<SameNameState>() != core_hardening_ns::OtherStateEvent());

  ecs::World world;
  std::vector<Entity> mine;
  for (int i = 0; i < 4; ++i) {
    mine.push_back(world.Create());
    world.Add<SameNameState>(mine.back());
    world.Add<SameNameBadge>(mine.back());
    core_hardening_ns::AddOtherState(world, world.Create());
  }
  CHECK(world.ComponentCount<SameNameState>() == 4u);
  CHECK(world.ComponentCount<SameNameBadge>() == 4u);
  for (const Entity entity : mine) {
    CHECK(world.Get<SameNameState>(entity).hp == 7);
    CHECK(world.Get<SameNameBadge>(entity).rank == 9);
  }
}

TEST_CASE("ECS: a stable key resolves to the id it was bound to last") {
  const ecs::ComponentKey key = ecs::MakeComponentKey("test.rebound_key");
  ecs::BindComponentKey(key, 11u);
  ecs::BindComponentKey(key, 12u);
  CHECK(ecs::ComponentIdForKey(key) == 12u);
}
