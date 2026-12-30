#include <doctest.h>

#include <mosaic/base/reflect.hpp>
#include <mosaic/core/json_reflect.hpp>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string_view>

using namespace mosaic;
namespace fs = std::filesystem;

namespace {

struct JsonViewTestSettings {
  f32 volume = 1.0f;
  bool muted = false;
  i32 retries = 3;
  u32 seed = 0;
  std::string label;
};

enum class JsonViewTestMode : u32 { Alpha = 0, Beta = 7, Gamma = 42 };

struct JsonViewTestChild {
  std::string tag;
  u32 count = 0;
  std::vector<u32> values;
};

struct JsonViewTestNested {
  JsonViewTestMode mode = JsonViewTestMode::Alpha;
  std::vector<f32> weights;
  std::vector<JsonViewTestChild> children;
};

fs::path TempPath(const char *stem) {
  static std::atomic<int> counter{0};
  const fs::path dir = fs::temp_directory_path() / "gengine_json_view";
  fs::create_directories(dir);
  return dir / (std::string(stem) + std::to_string(counter.fetch_add(1)) + ".json");
}

} /* namespace */

MOSAIC_REFLECT_COMPONENT(JsonViewTestChild, tag, count, values)
MOSAIC_REFLECT_COMPONENT(JsonViewTestNested, mode, weights, children)

MOSAIC_REFLECT_BEGIN(JsonViewTestSettings)
MOSAIC_REFLECT_FIELD(volume)
MOSAIC_REFLECT_FIELD(muted)
MOSAIC_REFLECT_FIELD(retries)
MOSAIC_REFLECT_FIELD(seed)
MOSAIC_REFLECT_FIELD(label)
MOSAIC_REFLECT_END()

TEST_CASE("JsonView: MOSAIC_REFLECT_BEGIN registered the struct under its own name") {
  CHECK(std::string_view(Reflect<JsonViewTestSettings>::name) == "JsonViewTestSettings");
}

TEST_CASE("JsonView: save/load round-trips every supported field type") {
  JsonViewTestSettings s;
  s.volume = 0.42f;
  s.muted = true;
  s.retries = -7;
  s.seed = 12345u;
  s.label = "hello world";

  const fs::path path = TempPath("roundtrip");
  REQUIRE(core::SaveJson(s, path));

  JsonViewTestSettings loaded;
  REQUIRE(core::LoadJson(loaded, path));
  CHECK(loaded.volume == doctest::Approx(0.42f));
  CHECK(loaded.muted == true);
  CHECK(loaded.retries == -7);
  CHECK(loaded.seed == 12345u);
  CHECK(loaded.label == "hello world");

  fs::remove_all(path.parent_path());
}

TEST_CASE("JsonView: missing file fails cleanly") {
  JsonViewTestSettings s;
  CHECK_FALSE(core::LoadJson(s, "does/not/exist.json"));
}

TEST_CASE("JsonView: malformed JSON fails cleanly, no throw escapes") {
  const fs::path path = TempPath("malformed");
  {
    std::ofstream f(path);
    f << "{ this is not valid json";
  }
  JsonViewTestSettings s;
  CHECK_FALSE(core::LoadJson(s, path));
  fs::remove_all(path.parent_path());
}

TEST_CASE("JsonView: wrong-typed field fails the whole load, not a partial apply") {
  const fs::path path = TempPath("wrongtype");
  {
    std::ofstream f(path);
    f << R"({"volume": "not a number", "muted": true, "retries": 5, "seed": 1, "label": "x"})";
  }
  JsonViewTestSettings s;
  s.retries = 99; /* pre-call value must survive the aborted load */
  CHECK_FALSE(core::LoadJson(s, path));
  CHECK(s.retries == 99);
  fs::remove_all(path.parent_path());
}

TEST_CASE("JsonView: missing keys keep the caller's pre-call values") {
  const fs::path path = TempPath("partial");
  {
    std::ofstream f(path);
    f << R"({"volume": 0.75})";
  }
  JsonViewTestSettings s;
  s.muted = true;
  s.retries = 42;
  s.label = "kept";
  REQUIRE(core::LoadJson(s, path));
  CHECK(s.volume == doctest::Approx(0.75f));
  CHECK(s.muted == true);
  CHECK(s.retries == 42);
  CHECK(s.label == "kept");
  fs::remove_all(path.parent_path());
}

TEST_CASE("JsonView: enums and arrays (scalar + nested struct) round-trip") {
  JsonViewTestNested n;
  n.mode = JsonViewTestMode::Gamma;
  n.weights = {0.5f, 1.5f, -2.0f};
  n.children.push_back({"first", 3, {10u, 20u}});
  n.children.push_back({"second", 0, {}});

  const fs::path path = TempPath("nested");
  REQUIRE(core::SaveJson(n, path));

  JsonViewTestNested loaded;
  loaded.weights = {9.0f}; /* pre-call content must be fully replaced, not appended to */
  REQUIRE(core::LoadJson(loaded, path));
  CHECK(loaded.mode == JsonViewTestMode::Gamma);
  REQUIRE(loaded.weights.size() == 3);
  CHECK(loaded.weights[1] == doctest::Approx(1.5f));
  CHECK(loaded.weights[2] == doctest::Approx(-2.0f));
  REQUIRE(loaded.children.size() == 2);
  CHECK(loaded.children[0].tag == "first");
  CHECK(loaded.children[0].count == 3);
  REQUIRE(loaded.children[0].values.size() == 2);
  CHECK(loaded.children[0].values[1] == 20u);
  CHECK(loaded.children[1].tag == "second");
  CHECK(loaded.children[1].values.empty());
  fs::remove_all(path.parent_path());
}

TEST_CASE("JsonView: wrong-typed array fails the whole load") {
  const fs::path path = TempPath("badarray");
  {
    std::ofstream f(path);
    f << R"({"mode": 7, "weights": "not an array", "children": []})";
  }
  JsonViewTestNested n;
  n.weights = {1.0f};
  CHECK_FALSE(core::LoadJson(n, path));
  REQUIRE(n.weights.size() == 1); /* pre-call value survives the aborted load */
  fs::remove_all(path.parent_path());
}

TEST_CASE("JsonView: LoadJsonText parses in-memory text (VFS-routed manifests)") {
  JsonViewTestNested n;
  REQUIRE(core::LoadJsonText(
      n, R"({"mode": 42, "weights": [1.0], "children": [{"tag": "t", "count": 1}]})", "inline"));
  CHECK(n.mode == JsonViewTestMode::Gamma);
  REQUIRE(n.children.size() == 1);
  CHECK(n.children[0].tag == "t");
  CHECK_FALSE(core::LoadJsonText(n, "{ not json", "inline"));
}

TEST_CASE("JsonView: LoadJsonStringMap reads a dynamic {key: text} object") {
  std::unordered_map<std::string, std::string> map;
  REQUIRE(core::LoadJsonStringMap(map, R"({"a": "x", "b": "y", "skipped": 3})", "inline"));
  CHECK(map.size() == 2);
  CHECK(map.at("a") == "x");
  CHECK(map.at("b") == "y");
  CHECK_FALSE(core::LoadJsonStringMap(map, R"([1,2,3])", "inline"));
  CHECK_FALSE(core::LoadJsonStringMap(map, "nope{", "inline"));
}

TEST_CASE("JsonView: non-finite floats write as the struct's default, never "
          "JSON null") {
  JsonViewTestSettings s;
  s.volume = std::numeric_limits<f32>::quiet_NaN();

  const fs::path path = TempPath("nonfinite");
  REQUIRE(core::SaveJson(s, path));

  /* A poisoned float that serialized as JSON null would throw on every later
     value(key, default) read  - reloading must not reproduce that. */
  JsonViewTestSettings loaded;
  REQUIRE(core::LoadJson(loaded, path));
  CHECK(loaded.volume == doctest::Approx(1.0f)); /* JsonViewTestSettings{}.volume default */
  fs::remove_all(path.parent_path());
}

TEST_CASE("JsonView rejects float overflow and arrays without operations before mutation") {
  using namespace mosaic::core;
  f32 value = 9.f;
  JsonFieldView field{.name = "data", .type = JsonFieldType::F32, .ptr = &value};
  CHECK_FALSE(LoadJsonFieldsFromText({&field, 1}, R"({"data":1e200})", "float").has_value());
  CHECK(value == 9.f);
  field.type = JsonFieldType::Array;
  CHECK_FALSE(LoadJsonFieldsFromText({&field, 1}, R"({"data":[]})", "array").has_value());
}

TEST_CASE("JsonValue: kinds, typed reads, and range checks") {
  auto doc = JsonValue::Parse(
      R"({"b": true, "i": -5, "u": 18446744073709551615, "f": 1.5, "s": "hi", "a": [1, 2]})");
  REQUIRE(doc.has_value());
  CHECK(doc->Kind() == JsonKind::Object);
  CHECK(doc->Size() == 6u);
  CHECK(doc->Find("b")->AsBool().value());
  CHECK(doc->Find("i")->AsI64().value() == -5);
  CHECK_FALSE(doc->Find("i")->AsU64().has_value());
  CHECK_FALSE(doc->Find("u")->AsI64().has_value());
  CHECK(doc->Find("u")->AsU64().value() == std::numeric_limits<u64>::max());
  CHECK(doc->Find("f")->AsF64().value() == doctest::Approx(1.5));
  CHECK(doc->Find("s")->AsString().value() == "hi");
  CHECK_FALSE(doc->Find("s")->AsI64().has_value());
  CHECK(doc->Find("a")->At(1).AsI64().value() == 2);
  CHECK(doc->Find("a")->At(9).IsNull());
  CHECK_FALSE(doc->Find("missing").has_value());

  u64 members = 0;
  doc->View().ForEachMember([&](std::string_view, JsonView) { ++members; });
  CHECK(members == 6u);
  CHECK_FALSE(JsonValue::Parse("{").has_value());
}

TEST_CASE("JsonValue: builders, Take/Erase, MergePatch, and deep copies") {
  JsonValue obj;
  REQUIRE(obj.Set("hp", JsonValue(10)));
  REQUIRE(obj.Set("name", JsonValue("grunt")));
  CHECK_FALSE(obj.Push(JsonValue(1)).has_value());

  JsonValue copy = obj;
  std::optional<JsonValue> hp = obj.Take("hp");
  REQUIRE(hp.has_value());
  CHECK(hp->View().AsI64().value() == 10);
  CHECK_FALSE(obj.Contains("hp"));
  CHECK(copy.Contains("hp")); /* copies are deep */
  CHECK(obj.Erase("name"));
  CHECK_FALSE(obj.Erase("name"));

  auto patch = JsonValue::Parse(R"({"hp": null, "armor": 3})");
  REQUIRE(patch.has_value());
  copy.MergePatch(patch->View());
  CHECK_FALSE(copy.Contains("hp"));
  CHECK(copy.Find("armor")->AsU64().value() == 3u);
  CHECK(copy == JsonValue::Parse(R"({"armor": 3, "name": "grunt"})").value());
}

TEST_CASE("JsonView: Read/WriteJsonObject range-check narrow integers and name the field") {
  using namespace mosaic::core;
  u8 small = 7;
  i16 delta = 0;
  JsonFieldView fields[] = {{.name = "small", .type = JsonFieldTypeOf<u8>(), .ptr = &small},
                            {.name = "delta", .type = JsonFieldTypeOf<i16>(), .ptr = &delta}};
  auto bad = JsonValue::Parse(R"({"small": 256, "delta": -3})");
  REQUIRE(bad.has_value());
  VoidResult r = ReadJsonObject(fields, bad->View(), "codec");
  REQUIRE_FALSE(r.has_value());
  CHECK(r.error().message.find("codec.small") != std::string::npos);
  CHECK(small == 7); /* validation runs before any field is applied */
  CHECK(delta == 0);

  auto good = JsonValue::Parse(R"({"small": 255, "delta": -32768})");
  REQUIRE(good.has_value());
  REQUIRE(ReadJsonObject(fields, good->View(), "codec"));
  CHECK(small == 255);
  CHECK(delta == -32768);

  Result<JsonValue> written = WriteJsonObject(fields);
  REQUIRE(written.has_value());
  CHECK(*written == *good);
}

namespace {
enum class JsonNamedMode : u8 { Idle = 0, Active = 3 };
struct JsonNamedModeHolder {
  JsonNamedMode mode = JsonNamedMode::Idle;
};
} /* namespace */

MOSAIC_REFLECT_ENUM(JsonNamedMode, Idle, Active)
MOSAIC_REFLECT_COMPONENT(JsonNamedModeHolder, mode)

TEST_CASE("Json reflection stores MOSAIC_REFLECT_ENUM'd enums by name and rejects anything else") {
  JsonNamedModeHolder holder{.mode = JsonNamedMode::Active};
  std::vector<core::JsonFieldView> fields;
  core::ForEachJsonField(holder, [&](core::JsonFieldView v) { fields.push_back(v); });

  const Result<JsonValue> written = core::WriteJsonObject(fields);
  REQUIRE(written.has_value());
  CHECK(written->Find("mode").value_or(JsonView{}).AsString().value_or("") == "Active");

  REQUIRE(core::LoadJsonText(holder, R"({"mode": "Idle"})", "holder").has_value());
  CHECK(holder.mode == JsonNamedMode::Idle);
  CHECK_FALSE(core::LoadJsonText(holder, R"({"mode": "Missing"})", "holder").has_value());
  CHECK_FALSE(core::LoadJsonText(holder, R"({"mode": 3})", "holder").has_value());
  CHECK(holder.mode == JsonNamedMode::Idle);

  /* A value outside the enumerator list has no name to write. */
  holder.mode = static_cast<JsonNamedMode>(9);
  CHECK_FALSE(core::WriteJsonObject(fields).has_value());
}
