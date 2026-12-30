// Scene files, projects on disk and the editor.core module.
#include <array>
#include <chrono>
#include <filesystem>
#include <thread>
#include <optional>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <mosaic/app/app.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/modules/module.hpp>

#include "editor_core_fixture.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/file_actions.hpp"
#include "modules/editor_core/file_dialogs.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/recovery.hpp"
#include "modules/editor_core/unsaved_changes.hpp"

namespace {

using namespace test;
namespace fs = std::filesystem;

std::string Utf8(const fs::path &path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

// An empty directory of its own, with a name outside ASCII.
fs::path Scratch(const char *name) {
  const fs::path base = PathFromUtf8<fs::path>(EDITOR_TEST_TMP);
  const auto make_dir = [&](std::string suffix) {
    fs::path path =
        base / PathFromUtf8<fs::path>(std::string(name) + suffix + "-\xC3\xA9\xE6\xB8\xAC");
    path.make_preferred(); // the spelling that Root() and the recent list report
    return path;
  };
  fs::path dir = make_dir("");
  std::error_code ec;
  fs::remove_all(dir, ec);
  if (ec || fs::exists(dir, ec)) {
    static u64 nonce = 0u;
    do {
      dir = make_dir("_" + std::to_string(++nonce));
      ec.clear();
      fs::remove_all(dir, ec);
    } while (ec || fs::exists(dir, ec));
  }
  fs::create_directories(dir, ec);
  REQUIRE_FALSE(ec);
  return dir;
}

void Write(const fs::path &path, const std::string &text) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream file(path, std::ios::binary);
  file << text;
  REQUIRE(file.good());
}

std::string ReadAll(const fs::path &path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

std::string Manifest(const std::string &id, const std::string &deps) {
  return R"({"id": ")" + id + R"(", "version": "1.0.0", "deps": [)" + deps + "]}";
}

// A zip archive with stored entries.
void WriteZip(const fs::path &path, const std::vector<std::pair<std::string, std::string>> &files) {
  std::string data, directory;
  const auto put = [](std::string &out, u32 value, int bytes) {
    for (int i = 0; i < bytes; ++i) {
      out += static_cast<char>((value >> (8 * i)) & 0xffu);
    }
  };
  for (const auto &[name, content] : files) {
    u32 crc = ~0u;
    for (const char c : content) {
      crc ^= static_cast<u8>(c);
      for (int i = 0; i < 8; ++i) {
        crc = (crc >> 1u) ^ ((crc & 1u) ? 0xedb88320u : 0u);
      }
    }
    crc = ~crc;
    const auto size = static_cast<u32>(content.size());
    const auto offset = static_cast<u32>(data.size());
    put(data, 0x04034b50u, 4);
    put(data, 20u, 2);
    put(data, 0u, 8); // flags, method, time, date
    put(data, crc, 4);
    put(data, size, 4);
    put(data, size, 4);
    put(data, static_cast<u32>(name.size()), 2);
    put(data, 0u, 2);
    data += name + content;
    put(directory, 0x02014b50u, 4);
    put(directory, 20u, 2);
    put(directory, 20u, 2);
    put(directory, 0u, 8);
    put(directory, crc, 4);
    put(directory, size, 4);
    put(directory, size, 4);
    put(directory, static_cast<u32>(name.size()), 2);
    put(directory, 0u, 12); // extra, comment, disk, attributes
    put(directory, offset, 4);
    directory += name;
  }
  const auto start = static_cast<u32>(data.size());
  data += directory;
  put(data, 0x06054b50u, 4);
  put(data, 0u, 4);
  put(data, static_cast<u32>(files.size()), 2);
  put(data, static_cast<u32>(files.size()), 2);
  put(data, static_cast<u32>(directory.size()), 4);
  put(data, start, 4);
  put(data, 0u, 2);
  Write(path, data);
}

std::vector<std::string> Ids(const ProjectManager &projects) {
  std::vector<std::string> ids;
  for (const ProjectPack &pack : projects.Packs()) {
    ids.push_back(pack.manifest.id);
  }
  return ids;
}

fs::path EnginePack(const fs::path &dir) {
  Write(dir / "engine" / "pack.json", R"({"id": "engine", "version": "1.0.0"})");
  Write(dir / "engine" / "data.txt", "engine");
  return dir / "engine";
}

// Answers with a path instead of showing anything.
struct FakeDialogs final : FileDialogs {
  std::string answer{};
  std::string directory{};
  std::string name{};
  int shown = 0;

  Result<std::string> OpenFile(const Filter &, const std::string &start) override {
    return Show(start, {});
  }
  Result<std::string> SaveFile(const Filter &, const std::string &start,
                               const std::string &suggested) override {
    return Show(start, suggested);
  }
  Result<std::string> PickDirectory(const std::string &start) override { return Show(start, {}); }

private:
  std::string Show(const std::string &start, const std::string &suggested) {
    ++shown;
    directory = start;
    name = suggested;
    return answer;
  }
};

} // namespace

TEST_CASE("scene document: save, reopen and keep the order") {
  const fs::path dir = Scratch("scene");
  Editor editor;
  CHECK(editor.document.Title() == "Untitled");
  CHECK_FALSE(editor.document.Save());

  const EditId root = editor.Create("Root");
  editor.Create("A", root);
  const EditId b = editor.Create("B", root);
  const EditId hinged = editor.Create("B1", b);
  editor.Create("B2", b);
  const EditId frame = editor.Create("C", root);
  editor.Create("Last");
  editor.World().Add<ecs::LightComponent>(editor.At(b)).intensity = 3.0f;
  editor.World().Add<ecs::JointComponent>(editor.At(hinged)).connected_entity = editor.At(frame);
  CHECK(editor.document.IsDirty());

  const auto shape = [&] {
    std::vector<std::string> lines;
    const auto visit = [&](auto &&self, ecs::Entity entity, int depth) -> void {
      lines.push_back(std::to_string(depth) + editor.Name(entity));
      const auto *links = editor.World().TryGet<ecs::HierarchyComponent>(entity);
      for (ecs::Entity child = links ? links->first_child : ecs::InvalidEntity; child.IsValid();
           child = editor.World().Get<ecs::HierarchyComponent>(child).next_sibling) {
        self(self, child, depth + 1);
      }
    };
    for (const ecs::Entity entity : editor.document.Roots()) {
      visit(visit, entity, 0);
    }
    return lines;
  };
  const std::vector<std::string> saved_shape = shape();

  const fs::path file = dir / PathFromUtf8<fs::path>("niveau-\xC3\xA9.scene.json");
  REQUIRE(editor.document.SaveAs(Utf8(file)));
  CHECK_FALSE(editor.document.IsDirty());
  CHECK(editor.document.Path() == Utf8(file));
  CHECK(editor.document.Title() == "niveau-\xC3\xA9");
  const std::string first = ReadAll(file);
  const u64 generation = editor.document.Generation();

  const auto opened = editor.document.Open(Utf8(file));
  REQUIRE_MESSAGE(opened.has_value(), opened.error().message);
  CHECK(editor.document.Generation() > generation);
  CHECK(editor.selection.IsEmpty());
  CHECK_FALSE(editor.undo.CanUndo());
  CHECK_FALSE(editor.At(root).IsValid());
  CHECK(shape() == saved_shape);
  const std::vector<ecs::Entity> joints = editor.types.Find("joint")->entities(editor.World());
  REQUIRE(joints.size() == 1u);
  CHECK(editor.Name(joints[0]) == "B1");
  const ecs::Entity connected = editor.World().Get<ecs::JointComponent>(joints[0]).connected_entity;
  REQUIRE(connected.IsValid());
  CHECK(editor.Name(connected) == "C");
  REQUIRE(editor.document.Save());
  CHECK(ReadAll(file) == first);

  // A failed open changes nothing.
  editor.Create("Unsaved");
  const std::vector<u8> before = editor.Blob();
  Write(dir / "broken.json", R"({"entities": [{"components": {"nope": {}}}]})");
  for (const fs::path &bad : {dir / "broken.json", dir / "missing.json", dir}) {
    CHECK_FALSE(editor.document.Open(Utf8(bad)));
  }
  CHECK(editor.Blob() == before);
  CHECK(editor.document.Path() == Utf8(file));
  CHECK(editor.document.IsDirty());
  CHECK(editor.undo.CanUndo());

  // A failed save keeps the path and stays dirty.
  CHECK_FALSE(editor.document.SaveAs(Utf8(dir / "broken.json" / "below-a-file.json")));
  CHECK_FALSE(editor.document.SaveAs(Utf8(dir)));
  CHECK(editor.document.Path() == Utf8(file));
  CHECK(editor.document.IsDirty());
  CHECK(ReadAll(file) == first);

  editor.document.New();
  CHECK(editor.World().EntityCount() == 0u);
  CHECK(editor.document.Path().empty());
  CHECK_FALSE(editor.document.IsDirty());
  editor.Create("First");
  editor.Create("Second");
  CHECK(editor.Name(editor.document.Roots().front()) == "First");
}

TEST_CASE("scene document: hooks of game code go on in every world") {
  Editor editor;
  int added = 0;
  editor.World().RegisterOnComponentAdded<ecs::LightComponent>(
      [](ecs::World &, ecs::Entity, void *count) { ++*static_cast<int *>(count); }, &added);
  const auto add = [&] { editor.World().Add<ecs::LightComponent>(editor.World().Create()); };
  add();
  CHECK(added == 1);
  REQUIRE(editor.document.BeginPlay({}));
  CHECK(added == 1); // copying the scene adds nothing
  add();
  CHECK(added == 2);
  editor.document.EndPlay();
  add();
  CHECK(added == 3);
  editor.document.New();
  add();
  CHECK(added == 4);
}

TEST_CASE("scene document: tells which components a file cannot hold") {
  Editor editor;
  const ecs::Entity entity = editor.World().Create();
  editor.World().Add<Link>(entity); // has a list of entities
  CHECK(editor.document.LeftOutOfFiles() == std::vector<std::string>{"Link"});
  editor.World().Remove<Link>(entity);
  CHECK(editor.document.LeftOutOfFiles().empty());
}

TEST_CASE("project: create, open with mods, and keep the old one on failure") {
  const fs::path dir = Scratch("project");
  ProjectManager projects(Utf8(EnginePack(dir)));
  CHECK_FALSE(projects.IsOpen());
  CHECK_FALSE(projects.Open(Utf8(dir / "missing")));
  CHECK_FALSE(projects.Open(Utf8(dir))); // no pack.json

  const fs::path game = dir / PathFromUtf8<fs::path>("jeu-\xC3\xA9");
  CHECK_FALSE(projects.Create(Utf8(game), "engine"));
  CHECK_FALSE(projects.Create(Utf8(game), ""));
  const auto created = projects.Create(Utf8(game), "my.game");
  REQUIRE_MESSAGE(created.has_value(), created.error().message);
  CHECK(projects.IsOpen());
  CHECK(projects.Root() == Utf8(game));
  CHECK(fs::is_directory(game / "assets" / "scenes"));
  CHECK(fs::is_directory(game / "assets" / "animations"));
  CHECK(fs::is_directory(game / "assets" / "materials"));
  CHECK(fs::is_directory(game / "src"));
  CHECK(fs::is_regular_file(game / ".editor" / "project.json"));
  CHECK(Ids(projects) == std::vector<std::string>{"my.game"});
  CHECK(projects.Packs()[0].is_base);
  CHECK(projects.Content().ReadText("data.txt").value() == "engine");
  const auto again = projects.Create(Utf8(game), "other");
  REQUIRE_FALSE(again);
  CHECK(again.error().category == ErrorCategory::InvalidArgument);

  Write(game / "data.txt", "game");
  Write(game / "mods" / "zz" / "pack.json", Manifest("zz", R"("my.game")"));
  Write(game / "mods" / "zz" / "data.txt", "zz");
  WriteZip(game / "mods" / "aa.zip",
           {{"pack.json", Manifest("aa", R"("zz")")}, {"data.txt", "aa"}});
  WriteZip(game / "mods" / "plain.zip", {{"readme.txt", "no manifest"}});
  Write(game / "mods" / "notes" / "readme.txt", "no manifest");
  const u64 generation = projects.Generation();
  const auto reopened = projects.Open(Utf8(game / ""));
  REQUIRE_MESSAGE(reopened.has_value(), reopened.error().message);
  CHECK(projects.Generation() > generation);
  CHECK(projects.Root() == Utf8(game));
  CHECK(Ids(projects) == std::vector<std::string>{"my.game", "zz", "aa"});
  CHECK(projects.Packs()[2].is_zip);
  CHECK(projects.Content().ReadText("data.txt").value() == "aa");
  Write(game / "scenes" / "port.scene.json", "{}");
  Write(game / ".git" / "config", "");
  Write(game / "mods" / "zz" / "textures" / "sand.png", "");
  CHECK(projects.Files().value() ==
        std::vector<std::string>{"data.txt", "scenes/port.scene.json", "textures/sand.png"});

  // Each failure names its cause and leaves the open project alone.
  const u64 kept = projects.Generation();
  const auto fails_with = [&](const std::string &directory, const char *part) {
    const auto opened = projects.Open(directory);
    REQUIRE_FALSE(opened);
    CAPTURE(opened.error().message);
    CHECK(opened.error().message.find(part) != std::string::npos);
    CHECK(projects.Root() == Utf8(game));
    CHECK(projects.Generation() == kept);
    CHECK(Ids(projects) == std::vector<std::string>{"my.game", "zz", "aa"});
    CHECK(projects.Content().ReadText("data.txt").value() == "aa");
  };
  fails_with(Utf8(dir / "missing"), "no project directory");

  const fs::path other = dir / "other";
  Write(other / "pack.json", Manifest("other", ""));
  Write(other / "mods" / "stray" / "pack.json", Manifest("stray", R"("engine")"));
  fails_with(Utf8(other), "does not depend on the project");
  Write(other / "mods" / "stray" / "pack.json", "{ not json");
  fails_with(Utf8(other), "stray");
  Write(other / "mods" / "stray" / "pack.json", Manifest("stray", R"("other", "absent")"));
  fails_with(Utf8(other), "absent");
  std::error_code ec;
  fs::remove_all(other / "mods", ec);
  Write(other / "mods" / "bad.zip", "not a zip");
  fails_with(Utf8(other), "bad.zip");

  // A project that does not name the engine pack still lies above it.
  fs::remove_all(other / "mods", ec);
  Write(other / "pack.json", R"({"id": "aaa", "version": "1.0.0", "load_order": -5})");
  Write(other / "data.txt", "aaa");
  REQUIRE(projects.Open(Utf8(other)));
  CHECK(projects.Content().ReadText("data.txt").value() == "aaa");

  // A failed Create leaves no pack.json behind.
  const fs::path blocked = dir / "blocked";
  Write(blocked / "mods" / "stray" / "pack.json", Manifest("stray", ""));
  CHECK_FALSE(projects.Create(Utf8(blocked), "new.game"));
  CHECK_FALSE(fs::exists(blocked / "pack.json"));

  const u64 open_generation = projects.Generation();
  projects.Close();
  CHECK_FALSE(projects.IsOpen());
  CHECK(projects.Packs().empty());
  CHECK(projects.Generation() > open_generation);
  CHECK_FALSE(projects.Content().ReadText("data.txt"));
  CHECK(projects.Files().value().empty());
}

TEST_CASE("project: settings that cannot be read are never replaced") {
  const fs::path dir = Scratch("config");
  ProjectManager projects(Utf8(EnginePack(dir)));
  const fs::path game = dir / "game";
  REQUIRE(projects.Create(Utf8(game), "my.game"));
  CHECK(projects.ConfigError().empty());
  ProjectConfig config = projects.Config();
  config.source_dir = "code";
  REQUIRE(projects.SaveConfig(config));
  const fs::path file = game / ".editor" / "project.json";
  const std::string good = ReadAll(file);

  // As a merge conflict leaves it.
  const std::string broken = "<<<<<<< HEAD\n" + good;
  Write(file, broken);
  REQUIRE(projects.Open(Utf8(game)));
  CHECK_FALSE(projects.ConfigError().empty());
  CHECK_FALSE(projects.SaveConfig(projects.Config()));
  CHECK(ReadAll(file) == broken);

  // Once repaired it is read first, because what was to be saved came from the defaults.
  Write(file, good);
  CHECK_FALSE(projects.SaveConfig(ProjectConfig{}));
  CHECK(ReadAll(file) == good);
  CHECK(projects.ConfigError().empty());
  CHECK(projects.Config().source_dir == "code");
  REQUIRE(projects.SaveConfig(projects.Config()));

  Write(file, broken);
  projects.ReloadConfig();
  CHECK(projects.Config().source_dir == "code");
  CHECK_FALSE(projects.SaveConfig(projects.Config()));
  projects.Close();
  CHECK(projects.ConfigError().empty());
}

TEST_CASE("recent projects: newest first, without the missing ones") {
  const fs::path dir = Scratch("recent");
  const std::string file = Utf8(dir / "state" / "recent.json");
  CHECK(ProjectManager::LoadRecent(file).empty());
  std::error_code ec;
  fs::create_directories(dir / "one", ec);
  fs::create_directories(dir / "two", ec);
  REQUIRE(ProjectManager::AddRecent(file, Utf8(dir / "one")));
  REQUIRE(ProjectManager::AddRecent(file, Utf8(dir / "two")));
  REQUIRE(ProjectManager::AddRecent(file, Utf8(dir / "one" / "")));
  CHECK(ProjectManager::LoadRecent(file) ==
        std::vector<std::string>{Utf8(dir / "one"), Utf8(dir / "two")});
  fs::remove_all(dir / "one", ec);
  CHECK(ProjectManager::LoadRecent(file) == std::vector<std::string>{Utf8(dir / "two")});
  Write(dir / "state" / "recent.json", "not json");
  CHECK(ProjectManager::LoadRecent(file).empty());
}

TEST_CASE("editor.core registers, runs and removes its services") {
  const fs::path dir = Scratch("module");
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app);
  const std::array catalog{EditorCoreModule()};
  ModuleManager modules;
  CHECK_FALSE(modules.ActivateModules(*app, catalog)); // no ProjectManager
  CHECK(app->Query<serialize::TypeRegistry>() == nullptr);

  ProjectManager projects(Utf8(EnginePack(dir)));
  REQUIRE(app->Provide(&projects));
  // A service that is taken makes activation fail half way; the rest must be taken back.
  UndoStack taken;
  REQUIRE(app->Provide(&taken));
  CHECK_FALSE(modules.ActivateModules(*app, catalog));
  CHECK(app->Query<serialize::TypeRegistry>() == nullptr);
  CHECK(app->Query<EntityDirectory>() == nullptr);
  CHECK(app->Query<SelectionService>() == nullptr);
  CHECK(app->Query<UndoStack>() == &taken);
  app->Unprovide<UndoStack>();

  REQUIRE(modules.ActivateModules(*app, catalog));
  CommandRegistry &commands = *app->Query<CommandRegistry>();
  SceneDocument &document = *app->Query<SceneDocument>();
  SelectionService &selection = *app->Query<SelectionService>();
  CHECK(commands.All().size() == 16u);
  CHECK_FALSE(commands.IsEnabled(*app, "scene.open")); // no FileDialogs
  CHECK_FALSE(commands.IsEnabled(*app, "edit.undo"));
  CHECK_FALSE(commands.IsEnabled(*app, "edit.delete"));
  CHECK_FALSE(commands.Run(*app, "scene.save"));

  const EditContext ctx{document, *app->Query<EntityDirectory>(), selection,
                        *app->Query<serialize::TypeRegistry>()};
  REQUIRE(app->Query<UndoStack>()->Execute(MakeCreateEntity(ctx, {.name = "A"})));
  REQUIRE(commands.Run(*app, "edit.duplicate"));
  CHECK(document.World().EntityCount() == 2u);
  REQUIRE(commands.Run(*app, "edit.select_all"));
  CHECK(selection.Ids().size() == 2u);
  REQUIRE(commands.Run(*app, "edit.delete"));
  CHECK(document.World().EntityCount() == 0u);
  REQUIRE(commands.Run(*app, "edit.undo"));
  CHECK(document.World().EntityCount() == 2u);
  REQUIRE(commands.Run(*app, "edit.redo"));
  CHECK(document.World().EntityCount() == 0u);
  REQUIRE(commands.Run(*app, "scene.new"));
  UnsavedChanges &unsaved = *app->Query<UnsavedChanges>();
  REQUIRE(unsaved.IsAsking());
  REQUIRE(unsaved.Answer(UnsavedAnswer::Discard));
  CHECK_FALSE(commands.IsEnabled(*app, "edit.undo"));

  REQUIRE(modules.DeactivateAll(*app));
  CHECK(app->Query<FileActions>() == nullptr);
  CHECK(app->Query<UnsavedChanges>() == nullptr);
  CHECK(app->Query<SceneDocument>() == nullptr);
  CHECK(app->Query<CommandRegistry>() == nullptr);
  CHECK(app->Query<UndoStack>() == nullptr);
  CHECK(app->Query<SelectionService>() == nullptr);
  CHECK(app->Query<EntityDirectory>() == nullptr);
  CHECK(app->Query<serialize::TypeRegistry>() == nullptr);
  CHECK(app->Query<ProjectManager>() == &projects);
  REQUIRE(modules.ActivateModules(*app, catalog));
  REQUIRE(modules.DeactivateAll(*app));
}

TEST_CASE("project: the file on disk behind a virtual path") {
  const fs::path dir = Scratch("disk-path");
  const fs::path game = dir / "game";
  Write(game / "pack.json", Manifest("game", ""));
  Write(game / "a.json", "{}");
  Write(game / "a.txt", "game");
  Write(game / "mods" / "m" / "pack.json", Manifest("m", R"("game")"));
  Write(game / "mods" / "m" / "a.json", "{}");
  Write(game / "mods" / "m" / "a.txt", "m");
  WriteZip(game / "mods" / "z.zip",
           {{"pack.json", Manifest("z", R"("m")")}, {"a.txt", "z"}, {"only.txt", "z"}});
  ProjectManager projects(Utf8(EnginePack(dir)));
  CHECK(projects.DiskPath("a.txt").empty());
  REQUIRE(projects.Open(Utf8(game)));
  std::error_code ec;
  const auto same = [&](std::string_view path, const fs::path &expected) {
    return fs::equivalent(PathFromUtf8<fs::path>(projects.DiskPath(path)), expected, ec);
  };
  CHECK(same("a.json", game / "a.json"));
  CHECK(same("a.txt", game / "mods" / "m" / "a.txt"));
  CHECK(projects.DiskPath("only.txt").empty());
  CHECK(projects.DiskPath("missing.txt").empty());
}

TEST_CASE("unsaved changes: an action waits for the answer") {
  UnsavedChanges unsaved;
  bool dirty = false, other_dirty = false, agree = true, fail = false;
  int saves = 0, runs = 0;
  const auto run = [&] { ++runs; };
  REQUIRE(unsaved.Add({.id = "a",
                       .title = [] { return std::string("A"); },
                       .is_dirty = [&] { return dirty; },
                       .save = [&]() -> Result<bool> {
                         if (fail)
                           return std::unexpected(Error{ErrorCategory::InvalidArgument, "full"});
                         saves += agree ? 1 : 0;
                         dirty = !agree;
                         return agree;
                       }}));
  REQUIRE(unsaved.Add({.id = "b",
                       .title = [] { return std::string("B"); },
                       .is_dirty = [&] { return other_dirty; },
                       .save = [&]() -> Result<bool> {
                         other_dirty = false;
                         return true;
                       }}));
  CHECK_FALSE(unsaved.Add({.id = "a",
                           .title = [] { return std::string(); },
                           .is_dirty = [] { return false; },
                           .save = []() -> Result<bool> { return true; }}));
  CHECK_FALSE(unsaved.Add({.id = "c"}));

  unsaved.Guard({}, run);
  CHECK(runs == 1);
  other_dirty = true;
  unsaved.Guard({"a"}, run); // only "a" counts
  CHECK(runs == 2);

  dirty = true;
  unsaved.Guard({}, run);
  CHECK(runs == 2);
  CHECK(unsaved.Titles() == std::vector<std::string>{"A", "B"});
  REQUIRE(unsaved.Answer(UnsavedAnswer::Cancel));
  CHECK_FALSE(unsaved.IsAsking());
  CHECK(runs == 2);
  CHECK(dirty);

  unsaved.Guard({}, run);
  fail = true;
  CHECK_FALSE(unsaved.Answer(UnsavedAnswer::Save));
  CHECK(unsaved.IsAsking());
  fail = false;
  agree = false; // called off in a file dialog
  REQUIRE(unsaved.Answer(UnsavedAnswer::Save));
  CHECK(unsaved.IsAsking());
  CHECK(runs == 2);
  agree = true;
  REQUIRE(unsaved.Answer(UnsavedAnswer::Save));
  CHECK_FALSE(unsaved.IsAsking());
  CHECK(runs == 3);
  CHECK(saves == 1);
  CHECK_FALSE(other_dirty);

  // The action may ask again.
  dirty = true;
  unsaved.Guard({}, [&] { unsaved.Guard({}, run); });
  REQUIRE(unsaved.Answer(UnsavedAnswer::Discard));
  CHECK(unsaved.IsAsking());
  REQUIRE(unsaved.Answer(UnsavedAnswer::Discard));
  CHECK(runs == 4);
  CHECK(unsaved.Remove("a"));
  CHECK_FALSE(unsaved.Remove("a"));
}

TEST_CASE("a renamed scene is saved under its new name, and read again when it was rewritten") {
  const fs::path dir = Scratch("scene_rename");
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app);
  ProjectManager projects(Utf8(EnginePack(dir)));
  REQUIRE(app->Provide(&projects));
  const std::array catalog{EditorCoreModule()};
  ModuleManager modules;
  REQUIRE(modules.ActivateModules(*app, catalog));
  UnsavedChanges &unsaved = *app->Query<UnsavedChanges>();
  SceneDocument &scene = *app->Query<SceneDocument>();
  const EditContext ctx{scene, *app->Query<EntityDirectory>(), *app->Query<SelectionService>(),
                        *app->Query<serialize::TypeRegistry>()};
  const auto create = [&](const char *name) {
    REQUIRE(app->Query<UndoStack>()->Execute(MakeCreateEntity(ctx, {.name = name})));
  };
  const fs::path game = dir / "game";
  REQUIRE(projects.Create(Utf8(game), "my.game"));
  create("A");
  // As a dialog may spell it.
  REQUIRE(scene.SaveAs(Utf8(game / "." / "scenes" / "old.scene.json")));

  const auto move = [&](const char *from, const char *to, std::vector<std::string> rewritten) {
    std::error_code ec;
    fs::rename(game / from, game / to, ec);
    REQUIRE_FALSE(ec);
    unsaved.Renamed({.from = from,
                     .to = to,
                     .from_disk = Utf8(game / from),
                     .to_disk = Utf8(game / to),
                     .rewritten = std::move(rewritten)});
  };
  const u64 generation = scene.Generation();
  move("scenes", "levels", {});
  CHECK(scene.Generation() == generation); // still the same world, with its undo history
  CHECK(app->Query<UndoStack>()->CanUndo());
  create("B");
  int runs = 0;
  unsaved.GuardRename([&] { ++runs; });
  CHECK(unsaved.IsAsking()); // nothing is renamed under unsaved changes
  REQUIRE(unsaved.Answer(UnsavedAnswer::Save));
  CHECK(runs == 1);
  CHECK(fs::exists(game / "levels" / "old.scene.json"));
  CHECK_FALSE(fs::exists(game / "scenes"));

  move("levels/old.scene.json", "levels/new.scene.json", {"levels/new.scene.json"});
  CHECK(scene.Generation() > generation);
  CHECK(scene.Title() == "new");
  CHECK(scene.Roots().size() == 2u);

  // Changes that the user gave up are gone, or a later save would write old references.
  create("C");
  unsaved.GuardRename([&] { move("levels", "maps", {}); });
  REQUIRE(unsaved.Answer(UnsavedAnswer::Discard));
  CHECK(scene.Roots().size() == 2u);
  CHECK_FALSE(scene.IsDirty());
  REQUIRE(scene.Save());
  CHECK_FALSE(fs::exists(game / "levels"));
  CHECK(modules.DeactivateAll(*app));
}

TEST_CASE("file actions: scenes and projects through dialogs") {
  const fs::path dir = Scratch("actions");
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app);
  ProjectManager projects(Utf8(EnginePack(dir)));
  FakeDialogs dialogs;
  Notifications notices;
  REQUIRE(app->Provide(&projects));
  REQUIRE(app->Provide<FileDialogs>(&dialogs));
  REQUIRE(app->Provide(&notices));
  const std::array catalog{EditorCoreModule()};
  ModuleManager modules;
  REQUIRE(modules.ActivateModules(*app, catalog));
  FileActions &files = *app->Query<FileActions>();
  UnsavedChanges &unsaved = *app->Query<UnsavedChanges>();
  CommandRegistry &commands = *app->Query<CommandRegistry>();
  SceneDocument &scene = *app->Query<SceneDocument>();
  const EditContext ctx{scene, *app->Query<EntityDirectory>(), *app->Query<SelectionService>(),
                        *app->Query<serialize::TypeRegistry>()};
  const auto create = [&] {
    REQUIRE(app->Query<UndoStack>()->Execute(MakeCreateEntity(ctx, {.name = "A"})));
  };
  files.SetRecentFile(Utf8(dir / "recent.json"));

  // A directory without a project is refused, not filled.
  const fs::path game = dir / "Harbor Game";
  std::error_code ec;
  fs::create_directories(game, ec);
  dialogs.answer = Utf8(game);
  REQUIRE(commands.Run(*app, "project.open"));
  CHECK_FALSE(projects.IsOpen());
  CHECK_FALSE(fs::exists(game / "pack.json"));
  CHECK(notices.Active().size() == 1u);
  REQUIRE(commands.Run(*app, "project.new"));
  REQUIRE(projects.IsOpen());
  CHECK(notices.Active().empty());
  CHECK(Ids(projects) == std::vector<std::string>{"harbor_game"});
  CHECK(files.RecentProjects().size() == 1u);

  // Saving a scene without a file asks for one, and may be called off.
  create();
  dialogs.answer.clear();
  REQUIRE(commands.Run(*app, "scene.save"));
  CHECK(scene.IsDirty());
  CHECK(dialogs.name == "Untitled.scene.json");
  CHECK(fs::equivalent(PathFromUtf8<fs::path>(dialogs.directory), game / "assets" / "scenes", ec));
  dialogs.answer = Utf8(game / "assets" / "scenes" / "port");
  REQUIRE(commands.Run(*app, "scene.save"));
  CHECK_FALSE(scene.IsDirty());
  CHECK(scene.Path() == Utf8(game / "assets" / "scenes" / "port.scene.json"));
  const int shown = dialogs.shown;
  REQUIRE(commands.Run(*app, "scene.save"));
  CHECK(dialogs.shown == shown);
  // What the file cannot hold is named, until a save leaves nothing out.
  serialize::TypeRegistry &types = *app->Query<serialize::TypeRegistry>();
  REQUIRE(types.Register<Link>("test.link", "Link", "Test"));
  const ecs::Entity linked = scene.Roots().front();
  scene.World().Add<Link>(linked);
  REQUIRE(commands.Run(*app, "scene.save"));
  REQUIRE(notices.Active().size() == 1u);
  CHECK(notices.Active().front().detail.ends_with(": Link"));
  scene.World().Remove<Link>(linked);
  REQUIRE(commands.Run(*app, "scene.save"));
  CHECK(notices.Active().empty());
  // What the project begins with outside of the editor.
  REQUIRE(commands.Run(*app, "project.startup_scene"));
  CHECK(app->Query<ProjectManager>()->Config().startup_scene == "assets/scenes/port.scene.json");
  notices.Dismiss("project.startup_scene");
  // The completed name was never confirmed in the dialog.
  CHECK_FALSE(commands.Run(*app, "scene.save_as"));

  create();
  files.OpenSceneAsset("assets/scenes/port.scene.json");
  REQUIRE(unsaved.IsAsking());
  CHECK(scene.World().EntityCount() == 2u);
  REQUIRE(unsaved.Answer(UnsavedAnswer::Discard));
  CHECK(scene.World().EntityCount() == 1u);
  CHECK(scene.Title() == "port");
  CHECK(notices.Active().empty());
  files.OpenSceneAsset("assets/scenes/missing.scene.json");
  CHECK(notices.Active().size() == 1u);

  // A rename takes the open scene along, and one that rewrites its file has it read again.
  notices.Dismiss("files");
  const fs::path scenes = game / "assets" / "scenes";
  fs::rename(scenes, game / "assets" / "levels", ec);
  REQUIRE_FALSE(ec);
  unsaved.Renamed({.from = "assets/scenes",
                   .to = "assets/levels",
                   .from_disk = Utf8(scenes),
                   .to_disk = Utf8(game / "assets" / "levels")});
  CHECK(scene.Path() == Utf8(game / "assets" / "levels" / "port.scene.json"));
  CHECK(notices.Active().empty());
  const u64 opened = scene.Generation();
  AssetRename elsewhere{.from = "a", .to = "b", .from_disk = "a", .to_disk = "b"};
  unsaved.Renamed(elsewhere);
  CHECK(scene.Generation() == opened);
  const fs::path file = PathFromUtf8<fs::path>(scene.Path());
  Write(file, ReadAll(file) + "\n");
  CHECK(scene.IsOutdated());
  elsewhere.rewritten = {"assets/levels/port.scene.json"};
  unsaved.Renamed(elsewhere);
  CHECK(scene.Generation() != opened);
  CHECK_FALSE(scene.IsOutdated());

  // Another program's version is replaced only when asked twice.
  create();
  const std::string theirs = ReadAll(file) + "\n";
  Write(file, theirs);
  CHECK_FALSE(commands.Run(*app, "scene.save"));
  CHECK(scene.IsDirty());
  CHECK(ReadAll(file) == theirs);
  REQUIRE(commands.Run(*app, "scene.save"));
  CHECK(ReadAll(file) != theirs);
  fs::rename(game / "assets" / "levels", scenes, ec);
  REQUIRE_FALSE(ec);
  files.OpenSceneAsset("assets/scenes/port.scene.json");
  REQUIRE(app->Query<UndoStack>()->Execute(
      MakeDeleteEntities(ctx, std::vector<EditId>{ctx.directory.Order(scene.World()).back()})));
  REQUIRE(commands.Run(*app, "scene.save"));

  create();
  REQUIRE(commands.Run(*app, "project.close"));
  CHECK(projects.IsOpen());
  REQUIRE(unsaved.Answer(UnsavedAnswer::Save));
  CHECK_FALSE(projects.IsOpen());
  CHECK(scene.Path().empty());
  CHECK_FALSE(commands.IsEnabled(*app, "project.close"));

  files.OpenProject(std::string(files.RecentProjects().front()));
  REQUIRE(projects.IsOpen());
  files.OpenSceneAsset("assets/scenes/port.scene.json");
  CHECK(scene.World().EntityCount() == 2u);
  REQUIRE(modules.DeactivateAll(*app));
}

namespace {

/// One run of the editor, without its window.
struct Run {
  ProjectManager projects;
  Notifications notices;
  std::optional<App> app;
  ModuleManager modules;

  explicit Run(const fs::path &engine) : projects(Utf8(engine)) {
    auto made = App::Create({.install_crash_handler = false, .log_to_console = false});
    REQUIRE(made);
    app.emplace(std::move(*made));
    REQUIRE(app->Provide(&projects));
    REQUIRE(app->Provide(&notices));
    const std::array catalog{EditorCoreModule()};
    REQUIRE(modules.ActivateModules(*app, catalog));
  }
  ~Run() { CHECK(modules.DeactivateAll(*app)); }

  SceneDocument &Scene() { return *app->Query<SceneDocument>(); }
  Recovery &Copies() { return *app->Query<Recovery>(); }
  void Create(const char *name) {
    const EditContext ctx{Scene(), *app->Query<EntityDirectory>(), *app->Query<SelectionService>(),
                          *app->Query<serialize::TypeRegistry>()};
    REQUIRE(app->Query<UndoStack>()->Execute(MakeCreateEntity(ctx, {.name = name})));
  }
};

[[nodiscard]] size_t Sessions(const fs::path &dir) {
  std::error_code ec;
  size_t count = 0u;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    ++count;
  }
  return count;
}

} // namespace

TEST_CASE("recovery: what a crashed run left comes back, unsaved") {
  const fs::path dir = Scratch("recovery");
  const fs::path engine = EnginePack(dir);
  const fs::path copies = dir / "copies";
  const std::string game = Utf8(dir / "game");
  const std::string file = Utf8(dir / "game" / "assets" / "scenes" / "port.scene.json");

  // Two runs crash: neither calls Finish. The second one had a scene without a file.
  std::string saved;
  {
    Run run(engine);
    run.Copies().Start(Utf8(copies));
    REQUIRE(run.projects.Create(game, "my.game"));
    run.Create("Saved");
    REQUIRE(run.Scene().SaveAs(file));
    saved = ReadAll(PathFromUtf8<fs::path>(file));
    run.Copies().Update(Recovery::kCopySeconds);
    CHECK(Sessions(copies) == 0u); // nothing is unsaved
    run.Create("Lost");
    run.Copies().Update(Recovery::kCopySeconds);
    CHECK(Sessions(copies) == 1u);
    CHECK(run.Scene().IsDirty());
    CHECK(run.Scene().Path() == file);
    CHECK(ReadAll(PathFromUtf8<fs::path>(file)) == saved);
  }
  Run run(engine);
  run.Copies().Start(Utf8(copies));
  CHECK(run.Copies().Found() == nullptr); // it may still be alive
  run.Copies().Update(Recovery::kDeadSeconds);
  REQUIRE(run.Copies().Found() != nullptr);
  REQUIRE(run.Copies().Found()->documents.size() == 1u);
  CHECK(run.Copies().Found()->documents[0].title == "port");

  SUBCASE("restored") {
    run.Copies().Restore();
    CHECK(run.Copies().Found() == nullptr);
    CHECK(run.projects.Root() == game);
    CHECK(run.Scene().Path() == file);
    CHECK(run.Scene().World().EntityCount() == 2u);
    CHECK(run.Scene().IsDirty());
    CHECK(Sessions(copies) == 1u); // the copy of this run
    REQUIRE(run.Scene().Save());
    CHECK(ReadAll(PathFromUtf8<fs::path>(file)) != saved);
    // A saved document has no copy for longer than a beat.
    run.Copies().Update(Recovery::kBeatSeconds);
    CHECK(Sessions(copies) == 0u);
  }
  SUBCASE("after the question about what is open now") {
    run.Create("Mine");
    run.Copies().Restore();
    UnsavedChanges &unsaved = *run.app->Query<UnsavedChanges>();
    REQUIRE(unsaved.IsAsking());
    CHECK(run.Scene().World().EntityCount() == 1u);
    REQUIRE(unsaved.Answer(UnsavedAnswer::Discard));
    CHECK(run.Scene().World().EntityCount() == 2u);
  }
  SUBCASE("discarded") {
    run.Copies().Discard();
    CHECK(Sessions(copies) == 0u);
    CHECK_FALSE(run.projects.IsOpen());
  }
  SUBCASE("left for later") {
    run.Copies().Later();
    CHECK(run.Copies().Found() == nullptr);
    CHECK(Sessions(copies) == 1u);
  }
  SUBCASE("copies that cannot be read stay") {
    Write(run.Copies().Found()->directory / "scene.copy", "{");
    run.Copies().Restore();
    CHECK(Sessions(copies) == 1u);
    REQUIRE(run.notices.Active().size() == 1u);
    CHECK(run.notices.Active()[0].level == NoticeLevel::Error);
  }
}

TEST_CASE("recovery: a run that is alive keeps its copies, and a clean end deletes them") {
  const fs::path dir = Scratch("recovery_alive");
  const fs::path engine = EnginePack(dir);
  const fs::path copies = dir / "copies";
  Run first(engine);
  first.Copies().Start(Utf8(copies));
  first.Create("A");
  first.Copies().WriteNow();
  REQUIRE(Sessions(copies) == 1u);

  Run second(engine);
  second.Copies().Start(Utf8(copies));
  std::this_thread::sleep_for(std::chrono::milliseconds(20)); // so that the times differ
  first.Copies().Update(Recovery::kBeatSeconds);
  second.Copies().Update(Recovery::kDeadSeconds);
  CHECK(second.Copies().Found() == nullptr);
  CHECK(Sessions(copies) == 1u);

  // While playing, the copy has the edited scene.
  REQUIRE(first.Scene().BeginPlay({}));
  first.Scene().World().Clear();
  first.Copies().WriteNow();
  first.Copies().Update(Recovery::kCopySeconds);
  CHECK(first.Scene().Play() == PlayMode::Playing);
  REQUIRE(first.Scene().WriteCopy(Utf8(dir / "other.json")));
  CHECK(ReadAll(dir / "other.json").find("\"A\"") != std::string::npos);

  first.Copies().Finish();
  CHECK(Sessions(copies) == 0u);
}
