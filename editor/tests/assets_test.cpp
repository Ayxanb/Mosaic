#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

#include <doctest/doctest.h>

#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_2d/components.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "modules/editor_assets/asset_index.hpp"
#include "modules/editor_assets/asset_ops.hpp"
#include "modules/editor_assets/byte_cache.hpp"
#include "modules/editor_assets/json_compare.hpp"
#include "modules/editor_core/asset_rename.hpp"
#include "shader_tools/shader_build.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;
namespace fs = std::filesystem;

[[nodiscard]] std::string Utf8(const fs::path &path) {
  const auto text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}

[[nodiscard]] fs::path Scratch(const char *name) {
  const fs::path base = PathFromUtf8<fs::path>(EDITOR_TEST_TMP);
  fs::path dir = base / name;
  std::error_code ec;
  fs::remove_all(dir, ec);
  if (ec || fs::exists(dir, ec)) {
    static u64 nonce = 0u;
    do {
      dir = base / (std::string(name) + "_" + std::to_string(++nonce));
      ec.clear();
      fs::remove_all(dir, ec);
    } while (ec || fs::exists(dir, ec));
  }
  fs::create_directories(dir, ec);
  REQUIRE_FALSE(ec);
  return dir;
}

void Write(const fs::path &file, std::string_view text) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << text;
}

[[nodiscard]] std::string Manifest(std::string_view id, std::string_view deps) {
  return R"({"id":")" + std::string(id) +
         R"(","version":"1.0.0","host_api":"^0.3.0","load_order":0,)" + R"("deps":[)" +
         std::string(deps) + "]}";
}

// An index of loose names, without files behind them.
[[nodiscard]] AssetIndex Index(std::vector<std::string> paths) {
  std::ranges::sort(paths);
  AssetIndex index;
  for (std::string &path : paths) {
    const AssetKind kind = KindOfPath(path);
    index.files.push_back({.path = std::move(path), .kind = kind, .packs = {0u}});
  }
  return index;
}

// "  name" per row, a slash after a directory.
[[nodiscard]] std::vector<std::string> Lines(const std::vector<AssetNode> &tree,
                                             const std::vector<AssetRow> &rows) {
  std::vector<std::string> lines;
  for (const AssetRow &row : rows) {
    const AssetNode &node = tree[row.node];
    lines.push_back(std::string(row.depth * 2u, ' ') + std::string(node.Name()) +
                    (node.file == kNoFile ? "/" : ""));
  }
  return lines;
}

[[nodiscard]] std::vector<std::string> Paths(const std::vector<AssetNode> &tree,
                                             const std::vector<u32> &nodes) {
  std::vector<std::string> paths;
  for (const u32 node : nodes) {
    paths.push_back(tree[node].path);
  }
  return paths;
}

[[nodiscard]] std::vector<JsonValue> Parsed(std::initializer_list<const char *> documents) {
  std::vector<JsonValue> layers;
  for (const char *document : documents) {
    Result<JsonValue> value = JsonValue::Parse(document);
    REQUIRE(value.has_value());
    layers.push_back(std::move(*value));
  }
  return layers;
}

// "<mark> <origin> left | right" per line, without indentation.
[[nodiscard]] std::vector<std::string> Sides(const std::vector<JsonRow> &rows) {
  std::vector<std::string> out;
  for (const JsonRow &row : rows) {
    const char *mark = row.change == JsonChange::Added     ? "+"
                       : row.change == JsonChange::Removed ? "-"
                       : row.change == JsonChange::Changed ? "*"
                                                           : "=";
    out.push_back(std::string(mark) + std::to_string(row.origin) + " " + row.left + " | " +
                  row.right);
  }
  return out;
}

using Strings = std::vector<std::string>;

} // namespace

TEST_CASE("kinds follow the extension, and scenes and prefabs the name before .json") {
  CHECK(KindOfPath("a/b.glb") == AssetKind::Mesh);
  CHECK(KindOfPath("a/b.PNG") == AssetKind::Texture);
  CHECK(KindOfPath("b.ktx2") == AssetKind::Texture);
  CHECK(KindOfPath("b.ogg") == AssetKind::Sound);
  CHECK(KindOfPath("b.slang") == AssetKind::Shader);
  CHECK(KindOfPath("scenes/port.scene.json") == AssetKind::Scene);
  CHECK(KindOfPath("crate.prefab.json") == AssetKind::Prefab);
  CHECK(KindOfPath("anim/hero.animgraph") == AssetKind::AnimGraph);
  CHECK(KindOfPath("src/game.cpp") == AssetKind::Code);
  CHECK(KindOfPath("source/modules/combat/combat_module.hpp") == AssetKind::Code);
  CHECK(KindOfPath("CMakeLists.txt") == AssetKind::Code);
  CHECK(KindOfPath("scenes/notes.json") == AssetKind::Other);
  CHECK(KindOfPath("scene.json") == AssetKind::Other);
  CHECK(KindOfPath("meshes.glb/readme") == AssetKind::Other);
  CHECK(KindOfPath(".png") == AssetKind::Other);
  CHECK(AssetExtension("a.b/c") == "");
  CHECK(AssetExtension("a/c.tar.gz") == "gz");
}

TEST_CASE("the tree lists directories first and opens only what is open") {
  const AssetIndex index = Index({"zeta.txt", "textures/b.png", "textures/a.png",
                                  "textures/old/c.png", "alpha.glb", "audio/hit.wav"});
  const std::vector<AssetNode> tree = BuildTree(index);
  CHECK(Lines(tree, TreeRows(tree, {})) == Strings{"audio/", "textures/", "alpha.glb", "zeta.txt"});
  CHECK(Lines(tree, TreeRows(tree, {"textures", "textures/old"})) ==
        Strings{"audio/", "textures/", "  old/", "    c.png", "  a.png", "  b.png", "alpha.glb",
                "zeta.txt"});

  const u32 old = FindNode(tree, "textures/old");
  CHECK(tree[old].path == "textures/old");
  CHECK(tree[tree[old].parent].path == "textures");
  CHECK(FindNode(tree, "textures/gone") == 0u);
  CHECK(FindNode(tree, "textures/ol") == 0u);
  CHECK(Paths(tree, GridNodes(tree, FindNode(tree, "textures"))) ==
        Strings{"textures/old", "textures/a.png", "textures/b.png"});
  CHECK(BuildTree(AssetIndex{}).size() == 1u);
}

TEST_CASE("search and kinds keep the directories above what passes") {
  const AssetIndex index = Index({"textures/oak_albedo.png", "textures/sand.png", "meshes/oak.glb",
                                  "scenes/port.scene.json", "notes.txt"});
  const std::vector<AssetNode> tree = BuildTree(index);
  const auto lines = [&](std::string_view query, u32 kinds) {
    const std::vector<u8> passes = FilterFiles(index, query, kinds);
    return Lines(tree, TreeRows(tree, {}, &passes));
  };
  CHECK(lines("OAK", 0u) == Strings{"meshes/", "  oak.glb", "textures/", "  oak_albedo.png"});
  // Characters in order, spaces aside, over the whole path.
  CHECK(lines("tex alb", 0u) == Strings{"textures/", "  oak_albedo.png"});
  CHECK(lines("koa", 0u).empty());
  CHECK(lines("", 1u << static_cast<u32>(AssetKind::Scene)) ==
        Strings{"scenes/", "  port.scene.json"});
  CHECK(lines("oak", 1u << static_cast<u32>(AssetKind::Mesh)) == Strings{"meshes/", "  oak.glb"});
  CHECK(lines("", (1u << static_cast<u32>(AssetKind::Mesh)) |
                      (1u << static_cast<u32>(AssetKind::Other))) ==
        Strings{"meshes/", "  oak.glb", "notes.txt"});

  const std::vector<u8> passes = FilterFiles(index, "png", 0u);
  CHECK(Paths(tree, GridNodes(tree, 0u, &passes)) ==
        Strings{"textures/oak_albedo.png", "textures/sand.png"});
  CHECK(GridNodes(tree, FindNode(tree, "meshes"), &passes).empty());
}

TEST_CASE("a project with two mods: the same files as the manager lists, their packs and marks") {
  const fs::path dir = Scratch("mods");
  Write(dir / "engine" / "pack.json", Manifest("engine", ""));
  Write(dir / "engine" / "engine_only.txt", "");
  const fs::path game = dir / "game";
  Write(game / "pack.json", Manifest("game", R"("engine")"));
  Write(game / "data.json", R"({"name": "crate", "mass": 4, "tags": ["wood"]})");
  Write(game / "textures" / "sand.png", "base");
  Write(game / "scenes" / "port.scene.json", "{}");
  Write(game / ".git" / "config", "");
  Write(game / "mods" / "alpha" / "pack.json", Manifest("alpha", R"("game")"));
  Write(game / "mods" / "alpha" / "data.json", R"({"mass": 9, "tags": {"$append": ["heavy"]}})");
  Write(game / "mods" / "alpha" / "textures" / "sand.png", "alpha");
  Write(game / "mods" / "beta" / "pack.json", Manifest("beta", R"("alpha")"));
  Write(game / "mods" / "beta" / "data.json", R"({"color": "red"})");
  Write(game / "mods" / "beta" / "extra.txt", "");

  ProjectManager projects(Utf8(dir / "engine"));
  const VoidResult opened = projects.Open(Utf8(game));
  CHECK_MESSAGE(opened.has_value(), opened.error().message);
  if (!opened)
    return;
  std::vector<ProjectPack> packs(projects.Packs().begin(), projects.Packs().end());
  const Result<AssetIndex> index = ScanAssets(packs);
  REQUIRE_MESSAGE(index.has_value(), index.error().message);

  Strings paths;
  for (const AssetFile &file : index->files) {
    paths.push_back(file.path);
  }
  CHECK(paths == projects.Files().value());
  CHECK(paths == Strings{"data.json", "extra.txt", "scenes/port.scene.json", "textures/sand.png"});

  const auto owners = [&](const AssetFile &file) {
    Strings ids;
    for (const u32 pack : file.packs) {
      ids.push_back(index->packs[pack].manifest.id);
    }
    return ids;
  };
  CHECK(owners(index->files[0]) == Strings{"game", "alpha", "beta"});
  CHECK(MarkOf(index->files[0]) == AssetMark::Patched);
  CHECK(owners(index->files[1]) == Strings{"beta"});
  CHECK(MarkOf(index->files[1]) == AssetMark::None);
  CHECK(MarkOf(index->files[2]) == AssetMark::None);
  CHECK(owners(index->files[3]) == Strings{"game", "alpha"});
  CHECK(MarkOf(index->files[3]) == AssetMark::Overridden);

  const auto content = MountPacks(index->packs);
  REQUIRE(content.has_value());
  CHECK((*content)->ReadText("textures/sand.png").value() == "alpha");
  CHECK(DiskPath(index->packs[1], "textures/sand.png") ==
        index->packs[1].path + "/textures/sand.png");

  CHECK(FindFile(*index, "extra.txt") == &index->files[1]);
  CHECK(FindFile(*index, "extra") == nullptr);
  // What a watcher of the project directory reports, as the paths of the listing.
  CHECK(VirtualPathOf(index->packs, "textures\\sand.png") == "textures/sand.png");
  CHECK(VirtualPathOf(index->packs, "mods/alpha/textures/sand.png") == "textures/sand.png");
  CHECK(VirtualPathOf(index->packs, "mods\\beta\\new.txt") == "new.txt");
  CHECK(VirtualPathOf(index->packs, "mods/beta").empty());
  CHECK(VirtualPathOf(index->packs, "mods/unknown/a.txt").empty());
  CHECK(VirtualPathOf(index->packs, ".git/config").empty());
  CHECK(VirtualPathOf(index->packs, "*") == "*");

  const auto layers = PatchLayers(*index, index->files[0]);
  REQUIRE_MESSAGE(layers.has_value(), layers.error().message);
  REQUIRE(layers->size() == 3u);
  CHECK((*layers)[0].Find("mass")->AsI64().value() == 4);
  CHECK((*layers)[2] == (*content)->ResolvePatchedJson("data.json").value().value);
  CHECK(Sides(CompareJson(*layers)) ==
        Strings{"=0 { | {", "+2  | \"color\": \"red\"", "*1 \"mass\": 4 | \"mass\": 9",
                "=0 \"name\": \"crate\" | \"name\": \"crate\"",
                "*1 \"tags\": [\"wood\"] | \"tags\": [\"wood\",\"heavy\"]", "=0 } | }"});
}

TEST_CASE("JSON comparison: added, removed, changed, nested and the layer of each") {
  const auto layers = Parsed({R"({"a": 1, "gone": true, "keep": {"x": 1, "y": 2}})",
                              R"({"a": 2, "keep": {"x": 1, "y": 2}})",
                              R"({"a": 2, "keep": {"x": 1, "y": 3, "z": null}, "new": "n"})"});
  CHECK(Sides(CompareJson(layers)) ==
        Strings{"=0 { | {", "*1 \"a\": 1 | \"a\": 2", "-1 \"gone\": true | ",
                "=0 \"keep\": { | \"keep\": {", "=0 \"x\": 1 | \"x\": 1", "*2 \"y\": 2 | \"y\": 3",
                "+2  | \"z\": null", "=0 } | }", "+2  | \"new\": \"n\"", "=0 } | }"});
  const std::vector<JsonRow> rows = CompareJson(layers);
  CHECK(rows[4].depth == 2u);
  CHECK(rows.back().depth == 0u);

  // A value that changed and changed back stays as it was since the last change.
  const auto back = Parsed({R"({"a": 1})", R"({"a": 2})", R"({"a": 1})"});
  CHECK(Sides(CompareJson(back)) == Strings{"=0 { | {", "=0 \"a\": 1 | \"a\": 1", "=0 } | }"});
}

TEST_CASE("JSON comparison of arrays aligns at both ends and keeps short plain ones on one line") {
  const auto prepended =
      Parsed({R"([{"n": "a"}, {"n": "b"}])", R"([{"n": "first"}, {"n": "a"}, {"n": "b"}])"});
  const std::vector<std::string> lines = Sides(CompareJson(prepended));
  REQUIRE(lines.size() == 11u);
  CHECK(lines[0] == "=0 [ | [");
  CHECK(lines[1] == "+1  | {");
  CHECK(lines[2] == "+1  | \"n\": \"first\"");
  CHECK(lines[4] == "=0 { | {");
  CHECK(std::ranges::count_if(lines, [](const std::string &l) { return l[0] != '='; }) == 3);

  const auto edited = Parsed({R"([[1], [2], [3], [4]])", R"([[1], [3], [4]])"});
  CHECK(Sides(CompareJson(edited)) == Strings{"=0 [ | [", "=0 [1] | [1]", "-1 [2] | ",
                                              "=0 [3] | [3]", "=0 [4] | [4]", "=0 ] | ]"});

  // Values of different shapes stand beside each other.
  const auto reshaped = Parsed({R"({"v": 3})", R"({"v": {"x": 1}})"});
  CHECK(Sides(CompareJson(reshaped)) ==
        Strings{"=0 { | {", "*1 \"v\": 3 | \"v\": {", "*1  | \"x\": 1", "*1  | }", "=0 } | }"});
  CHECK(CompareJson({}).empty());

  // Elements of a very long array are all told as changed where the array was.
  std::vector<JsonValue> longer;
  for (u32 layer = 0u; layer < 3u; ++layer) {
    JsonValue array = JsonValue::Array();
    for (u32 i = 0u; i < 50'000u; ++i) {
      (void)array.Push(JsonValue(i + layer * 100'000u));
    }
    longer.push_back(std::move(array));
  }
  const std::vector<JsonRow> many = CompareJson(longer);
  REQUIRE(many.size() == 50'002u);
  CHECK(many[1].origin == 2u);
}

TEST_CASE("the cache keeps its limit and returns what it lets go") {
  ByteCache<int> cache(100u);
  CHECK(cache.Insert("a", 1, 40u).empty());
  CHECK(cache.Insert("b", 2, 40u).empty());
  REQUIRE(cache.Find("a") != nullptr); // now b is the oldest
  CHECK(cache.Insert("c", 3, 40u) == std::vector<int>{2});
  CHECK(cache.Find("b") == nullptr);
  CHECK(cache.Bytes() == 80u);
  CHECK(cache.Insert("a", 4, 60u) == std::vector<int>{1});
  CHECK(cache.Bytes() == 100u);
  CHECK(cache.Insert("big", 5, 101u) == std::vector<int>{5});
  CHECK(cache.Count() == 2u);
  CHECK(cache.Insert("d", 6, 100u) == std::vector<int>{3, 4});
  CHECK(cache.Erase("d") == std::optional<int>(6));
  CHECK_FALSE(cache.Erase("d"));
  CHECK(cache.Bytes() == 0u);
  CHECK(cache.Insert("e", 7, 1u).empty());
  CHECK(cache.Clear() == std::vector<int>{7});
  CHECK(cache.Count() == 0u);
}

TEST_CASE("compiler errors in both layouts give file, line and message") {
  const auto short_form = ParseCompileLog(
      "Compiling tint.slang (fragment) failed: D:/p/shaders/tint.slang(7): error 30015: undefined "
      "identifier 'missing'.\r\n  float4 x;\r\n            ^~~~~~~\r\n"
      "D:/p/shaders/lib.slang(2): error 30019: expected a type\r\n"
      "error: slangc exited with status -1 while processing 'tint.slang'\r\n");
  REQUIRE(short_form.size() == 2u);
  CHECK(short_form[0].file == "D:/p/shaders/tint.slang");
  CHECK(short_form[0].line == 7u);
  CHECK(short_form[0].message == "undefined identifier 'missing'.");
  CHECK(short_form[1].line == 2u);

  const auto rich = ParseCompileLog("error[E30015]: undefined identifier\n"
                                    " --> D:/p/a b.slang:12:63\n"
                                    "   |\n"
                                    "12 | return missing;\n"
                                    "   |        ^^^^^^^ undefined identifier 'missing'.\n"
                                    "--'\n"
                                    "error: slangc exited with status -1\n");
  REQUIRE(rich.size() == 1u);
  CHECK(rich[0].file == "D:/p/a b.slang");
  CHECK(rich[0].line == 12u);
  CHECK(rich[0].message == "undefined identifier 'missing'.");

  const auto other = ParseCompileLog("error: cannot open 'x.slang'\n");
  REQUIRE(other.size() == 1u);
  CHECK(other[0].file.empty());
  CHECK(other[0].message == "error: cannot open 'x.slang'");
  CHECK(ParseCompileLog("").empty());
}

TEST_CASE("shader entry points and the files a shader includes") {
  const auto marked = ShaderEntries("// [shader(\"compute\")] void no() {}\n"
                                    "[shader(\"vertex\")]\nVsOut vs(uint id : SV_VertexID) {}\n"
                                    "[shader( \"x\" )]\n"
                                    "[shader(\"compute\")]\n[numthreads(8, 8, 1)]\n"
                                    "void reduce (uint3 id : SV_DispatchThreadID) {}\n");
  REQUIRE(marked.size() == 2u);
  CHECK(marked[0].name == "vs");
  CHECK(marked[0].stage == rhi::ShaderStage::Vertex);
  CHECK(marked[1].name == "reduce");
  CHECK(marked[1].stage == rhi::ShaderStage::Compute);

  const auto named = ShaderEntries("float4 fragmentMain() : SV_Target { return 0; }\n"
                                   "float4 myvertexMain() { return 0; }\n");
  REQUIRE(named.size() == 1u);
  CHECK(named[0].stage == rhi::ShaderStage::Fragment);
  CHECK(ShaderEntries("float3 Tint(float3 c) { return c; }\n").empty());

  const fs::path dir = Scratch("includes");
  Write(dir / "shaders" / "main.slang",
        "#include \"lib/color.slang\"\n// #include \"gone.slang\"\nimport noise;\n"
        "#include \"common.slang\"\n#include\n__include\n#include \"\n");
  Write(dir / "shaders" / "lib" / "color.slang", "#include \"../base.slang\"\n");
  Write(dir / "shaders" / "base.slang", "#include \"lib/color.slang\"\n");
  Write(dir / "shaders" / "noise.slang", "");
  Write(dir / "shaders" / "gone.slang", "");
  Assets assets;
  REQUIRE(assets.MountDirectory("game", Utf8(dir)));
  CHECK(ShaderDependencies(assets, "shaders/main.slang") ==
        Strings{"shaders/base.slang", "shaders/lib/color.slang", "shaders/noise.slang"});
}

// Runs the SDK's mosaic-cook, which finds slangc by itself.
TEST_CASE(
    "a shader compiles with mosaic-cook, and a broken include reports its own file and line") {
  const fs::path dir = Scratch("cook");
  Write(dir / "tint.slang", "#include \"lib.slang\"\n[shader(\"fragment\")]\n"
                            "float4 fragmentMain() : SV_Target { return Tint(); }\n");
  Write(dir / "lib.slang", "float4 Tint() { return float4(1, 0, 0, 1); }\n");
  fs::create_directories(dir / "out");
  const CompileRequest request{.cook = EDITOR_TEST_COOK,
                               .source = Utf8(dir / "tint.slang"),
                               .output_dir = Utf8(dir / "out"),
                               .name = "tint",
                               .entry = {"fragmentMain", rhi::ShaderStage::Fragment}};
  const VoidResult good = CompileShader(request);
  REQUIRE_MESSAGE(good.has_value(), good.error().message);
  CHECK(CompiledPath(request) == Utf8(dir / "out") + "/tint.fragment.spv");
  CHECK(fs::file_size(dir / "out" / "tint.fragment.spv") > 0u);

  Write(dir / "lib.slang", "// line one\nfloat4 Tint() { return missing; }\n");
  const VoidResult bad = CompileShader(request);
  REQUIRE_FALSE(bad);
  CAPTURE(bad.error().message);
  const auto errors = ParseCompileLog(bad.error().message);
  REQUIRE_FALSE(errors.empty());
  CHECK(errors[0].file.ends_with("lib.slang"));
  CHECK(errors[0].line == 2u);
  CHECK(errors[0].message.find("missing") != std::string::npos);
  // The last good result stays.
  CHECK(fs::file_size(dir / "out" / "tint.fragment.spv") > 0u);
}

TEST_CASE("asset_ops: create, rename with reference fixup, and delete") {
  const fs::path dir = Scratch("ops");
  const fs::path engine = dir / "engine";
  Write(engine / "pack.json", R"({"id":"engine","version":"0.2.0","load_order":-100})");
  const fs::path game = dir / "game";
  ProjectManager project(Utf8(engine));
  REQUIRE(project.Create(Utf8(game), "my.game").has_value());

  CHECK_FALSE(CreateAssetFolder(project, "../escape").has_value());
  CHECK_FALSE(CreateAssetFolder(project, "pack.json").has_value());
  REQUIRE(CreateAssetFolder(project, "textures").has_value());
  CHECK_FALSE(CreateAssetFolder(project, "textures").has_value());

  REQUIRE(CreateSceneFile(project, "scenes/main.scene.json").has_value());
  CHECK_FALSE(CreateSceneFile(project, "scenes/main.scene.json").has_value());
  CHECK_FALSE(CreateSceneFile(project, "scenes/bad.json").has_value());
  REQUIRE(CreateMaterialFile(project, "materials/crate.mat.json").has_value());
  REQUIRE(CreateAnimGraphFile(project, "anim/hero.animgraph").has_value());
  REQUIRE(CreatePrefabFile(project, "assets/prefabs/crate.prefab.json").has_value());
  CHECK_FALSE(CreatePrefabFile(project, "assets/prefabs/crate.json").has_value());
  REQUIRE(CreateShaderFile(project, "assets/shaders/tint.slang").has_value());
  CHECK_FALSE(CreateShaderFile(project, "assets/shaders/tint.hlsl").has_value());

  Write(game / "textures" / "wood.png", "png");
  Write(game / "materials" / "crate.mat.json",
        R"({"schema_version": 1, "albedo_map": "textures/wood.png"})");
  Write(game / "scenes" / "main.scene.json",
        R"({"schema_version": 1, "entities": [{"name": "textures/wood.png", "components": {)"
        R"("sprite": {"version": 1, "data": {"texture_path": )"
        R"({"guid": "00000000000000000000000000000000", "path": "textures/wood.png"}}}, )"
        R"("name": {"data": {"name": "textures/wood.png"}}, )"
        R"("game.unknown": {"data": {"skin": "textures/wood.png"}}}}]})");
  serialize::TypeRegistry types;
  REQUIRE(types.Register<ecs::SpriteComponent>("sprite", "Sprite", "2D"));
  REQUIRE(types.Register<ecs::NameComponent>("name", "Name", "Core"));
  const auto read = [&](const char *file) {
    std::ifstream in(game / file);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };

  // Rename single file and verify both references update.
  const auto renamed = RenameAsset(project, types, "textures/wood.png", "textures/oak.png");
  REQUIRE_MESSAGE(renamed.has_value(), renamed.error().message);
  CHECK(renamed->rewritten.size() == 2u);
  // Only the field that names an asset; a component without a description is reported.
  const auto scene = JsonValue::Parse(read("scenes/main.scene.json"));
  REQUIRE(scene.has_value());
  const JsonView entity = scene->Find("entities")->At(0u);
  CHECK(entity.Find("name")->AsString().value() == "textures/wood.png");
  const JsonView parts = *entity.Find("components");
  CHECK(
      parts.Find("sprite")->Find("data")->Find("texture_path")->Find("path")->AsString().value() ==
      "textures/oak.png");
  CHECK(parts.Find("name")->Find("data")->Find("name")->AsString().value() == "textures/wood.png");
  REQUIRE(renamed->warnings.size() == 1u);
  CHECK(renamed->warnings[0].contains("game.unknown"));
  CHECK_FALSE(fs::exists(game / "textures" / "wood.png"));
  CHECK(fs::exists(game / "textures" / "oak.png"));
  const std::string mat_text = read("materials/crate.mat.json");
  CHECK(mat_text.find("textures/oak.png") != std::string::npos);
  CHECK(mat_text.find("textures/wood.png") == std::string::npos);

  // Rename directory and verify prefixed references update.
  const auto renamed_dir = RenameAsset(project, types, "textures", "images");
  REQUIRE_MESSAGE(renamed_dir.has_value(), renamed_dir.error().message);
  CHECK(renamed_dir->rewritten.size() == 2u);
  CHECK(read("scenes/main.scene.json").contains("images/oak.png"));

  // Delete refuses pack.json and traversal, succeeds on valid file & folder.
  CHECK_FALSE(DeleteAsset(project, "pack.json").has_value());
  CHECK_FALSE(DeleteAsset(project, "../engine/pack.json").has_value());
  REQUIRE(DeleteAsset(project, "images/oak.png").has_value());
  CHECK_FALSE(fs::exists(game / "images" / "oak.png"));
  REQUIRE(DeleteAsset(project, "images").has_value());
  CHECK_FALSE(fs::exists(game / "images"));
  // What was deleted can be had back, even when a path is deleted twice.
  CHECK(fs::exists(game / ".editor" / "trash" / "1" / "images" / "oak.png"));
  CHECK(fs::exists(game / ".editor" / "trash" / "2" / "images"));
}

TEST_CASE("asset_ops: the files that would miss an asset") {
  const fs::path dir = Scratch("ops_users");
  Write(dir / "engine" / "pack.json", R"({"id":"engine","version":"0.2.0","load_order":-100})");
  const fs::path game = dir / "game";
  ProjectManager project(Utf8(dir / "engine"));
  REQUIRE(project.Create(Utf8(game), "my.game").has_value());
  constexpr std::string_view kMaterial = R"({"schema_version": 1, "albedo_map": "tex/a.png"})";
  Write(game / "tex" / "a.png", "png");
  Write(game / "tex" / "note.mat.json", kMaterial);
  Write(game / "materials" / "a.mat.json", kMaterial);
  Write(game / "materials" / "b.mat.json", R"({"schema_version": 1})");
  Write(game / "shaders" / "common.slang", "float One() { return 1.0; }\n");
  Write(game / "shaders" / "lit.slang", "#include \"common.slang\"\n");
  Write(game / "shaders" / "other.slang", "// #include \"common.slang\"\n");
  Write(game / "mods" / "hd" / "tex" / "a.png", "png");
  Write(game / "mods" / "hd" / "materials" / "c.mat.json", kMaterial);
  const serialize::TypeRegistry types;
  using Files = std::vector<std::string>;
  const auto users = [&](std::string_view path) {
    const auto found = FindAssetUsers(project, types, path);
    REQUIRE(found.has_value());
    return *found;
  };

  CHECK(users("tex/a.png") == Files{"materials/a.mat.json", "mods/hd/materials/c.mat.json",
                                    "mods/hd/tex/a.png", "tex/note.mat.json"});
  // What goes with a folder does not miss it.
  CHECK(users("tex") ==
        Files{"materials/a.mat.json", "mods/hd/materials/c.mat.json", "mods/hd/tex/a.png"});
  CHECK(users("shaders/common.slang") == Files{"shaders/lit.slang"});
  CHECK(users("materials/b.mat.json").empty());

  const auto renamed = RenameAsset(project, types, "shaders/common.slang", "shaders/base.slang");
  REQUIRE(renamed.has_value());
  REQUIRE(renamed->warnings.size() == 1u);
  CHECK(renamed->warnings[0].contains("shaders/lit.slang"));
}

TEST_CASE("a rename that cannot write a reference puts everything back") {
  const fs::path dir = Scratch("ops_rollback");
  Write(dir / "engine" / "pack.json", R"({"id":"engine","version":"0.2.0","load_order":-100})");
  const fs::path game = dir / "game";
  ProjectManager project(Utf8(dir / "engine"));
  REQUIRE(project.Create(Utf8(game), "my.game").has_value());
  constexpr std::string_view kMaterial = R"({"schema_version": 1, "albedo_map": "tex/a.png"})";
  Write(game / "tex" / "a.png", "png");
  Write(game / "materials" / "a.mat.json", kMaterial);
  Write(game / "materials" / "locked" / "b.mat.json", kMaterial);
  const auto read = [&](const fs::path &file) {
    std::ifstream in(file);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };

  // Windows refuses to replace a read-only file, other systems to write into such a directory.
  const fs::path locked = game / "materials" / "locked";
  constexpr fs::perms kWrite =
      fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
  fs::permissions(locked / "b.mat.json", kWrite, fs::perm_options::remove);
  fs::permissions(locked, kWrite, fs::perm_options::remove);
  const auto renamed = RenameAsset(project, serialize::TypeRegistry{}, "tex/a.png", "tex/b.png");
  fs::permissions(locked, fs::perms::owner_write, fs::perm_options::add);
  fs::permissions(locked / "b.mat.json", fs::perms::owner_write, fs::perm_options::add);
  if (renamed) {
    MESSAGE("this user may write everywhere, so nothing can fail");
    return;
  }
  CHECK(renamed.error().message.contains("materials/locked/b.mat.json"));
  CHECK(fs::exists(game / "tex" / "a.png"));
  CHECK_FALSE(fs::exists(game / "tex" / "b.png"));
  CHECK(read(game / "materials" / "a.mat.json") == kMaterial);
  CHECK(read(locked / "b.mat.json") == kMaterial);
}
