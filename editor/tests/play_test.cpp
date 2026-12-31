// Play mode and the game library, without a window.
#include <array>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <doctest/doctest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/ai/module.hpp>
#include <mosaic/animation/module.hpp>
#include <mosaic/app/app.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/module.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/scene/scene.hpp>
#include <mosaic/serialize/world_serializer.hpp>

#include "modules/editor_core/code_project.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/file_actions.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/undo_stack.hpp"
#include "modules/editor_play/game_build.hpp"
#include "modules/editor_play/game_library.hpp"
#include "modules/editor_play/output_log.hpp"
#include "modules/editor_play/output_window.hpp"
#include "modules/editor_play/play_module.hpp"
#include "modules/editor_play/play_session.hpp"
#include "modules/editor_theme/theme_tokens.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;
namespace fs = std::filesystem;

constexpr f64 kStep = 1.0 / 60.0;

void Require(const VoidResult &result) {
  REQUIRE_MESSAGE(result.has_value(), result.error().message);
}

[[nodiscard]] App MakeApp() {
  auto made = App::Create({.worker_threads = 2u});
  REQUIRE(made.has_value());
  return std::move(*made);
}

fs::path Scratch(const char *name) {
  const fs::path dir = PathFromUtf8<fs::path>(EDITOR_TEST_TMP) / name;
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  REQUIRE_FALSE(ec);
  return dir;
}

std::string Utf8(const fs::path &path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

void Write(const fs::path &path, const std::string &text) {
  std::ofstream file(path, std::ios::binary);
  file << text;
  REQUIRE(file.good());
}

// The pack that every project depends on.
std::string EnginePack() {
  const fs::path dir = PathFromUtf8<fs::path>(EDITOR_TEST_TMP) / "engine";
  std::error_code ec;
  fs::create_directories(dir, ec);
  REQUIRE_FALSE(ec);
  // The slow cases run in a process of their own, so the file must never be seen half written.
  if (!fs::exists(dir / "pack.json")) {
    const fs::path made = dir / std::format("pack-{:x}.tmp", std::random_device{}());
    Write(made, R"({"id": "engine", "version": "1.0.0"})");
    fs::rename(made, dir / "pack.json", ec);
    // Windows refuses it while another process, which was first, has the same file open.
    if (ec) {
      std::error_code ignored;
      fs::remove(made, ignored);
      REQUIRE(fs::exists(dir / "pack.json"));
    }
  }
  return Utf8(dir);
}

/// The editor without its window: the core, the engine's gameplay modules and play mode.
struct Editor {
  App app = MakeApp();
  ProjectManager project{EnginePack()};
  Notifications notices;
  ModuleManager modules;

  Editor() {
    REQUIRE(app.Provide(&project));
    REQUIRE(app.Provide(&notices));
    const std::array catalog{EditorPlayModule(), physics::MakePhysicsModuleDesc(),
                             ai::MakeAiModuleDesc(), animation::MakeAnimationModuleDesc(),
                             EditorCoreModule()};
    Require(modules.ActivateModules(app, catalog));
  }
  ~Editor() { CHECK(modules.DeactivateAll(app)); }

  template <typename T> T &Get() { return *app.Query<T>(); }
  SceneDocument &Document() { return Get<SceneDocument>(); }
  ecs::World &World() { return Document().World(); }
  UndoStack &History() { return Get<UndoStack>(); }
  ecs::Entity At(EditId id) { return Get<EntityDirectory>().Resolve(id); }
  EditContext Context() {
    return {Document(), Get<EntityDirectory>(), Get<SelectionService>(),
            Get<serialize::TypeRegistry>()};
  }
  std::vector<u8> Blob() {
    std::vector<u8> blob;
    serialize::SaveWorldToBlob(World(), Get<serialize::TypeRegistry>(), blob);
    return blob;
  }
  void Command(const char *id) { Require(Get<CommandRegistry>().Run(app, id)); }
  void Steps(int count) {
    for (int i = 0; i < count; ++i) {
      Require(app.RunStages(StageCadence::Fixed, kStep));
    }
  }
  u32 Bodies() {
    std::array<ecs::Entity, 64> found{};
    return Get<physics::Scene>().OverlapSphere({0.0f, 0.0f, 0.0f}, 1000.0f, found);
  }

  EditId Create(const char *name, glm::vec3 position = {}) {
    Require(History().Execute(
        MakeCreateEntity(Context(), {.name = name, .pose = {.position = position}})));
    return Get<SelectionService>().Primary();
  }
  EditId CreateBox(const char *name, glm::vec3 position) {
    const EditId id = Create(name, position);
    World().Add<ecs::ColliderComponent>(At(id));
    World().Add<ecs::RigidbodyComponent>(At(id));
    return id;
  }
  f32 Height(EditId id) { return World().Get<ecs::TransformComponent>(At(id)).position.y; }
};

} // namespace

TEST_CASE("play: ten sessions leave the scene as it was") {
  Editor editor;
  const EditId low = editor.CreateBox("Low", {0.0f, 5.0f, 0.0f});
  const EditId high = editor.CreateBox("High", {3.0f, 20.0f, 0.0f});
  const EditId gone = editor.Create("Gone");
  editor.Command("edit.delete");
  editor.Get<SelectionService>().Set(std::array{high, low});
  const std::vector<u8> before = editor.Blob();
  const size_t position = editor.History().Position();
  const u64 generation = editor.Document().Generation();
  CHECK(editor.Bodies() == 0u);

  for (int session = 0; session < 10; ++session) {
    editor.Command("play.toggle");
    CHECK(editor.Document().Play() == PlayMode::Playing);
    CHECK(editor.Blob() == before);
    CHECK_FALSE(editor.History().CanUndo());
    CHECK(editor.Document().IsDirty());
    editor.Steps(60);
    CHECK(editor.Height(low) < 1.0f);
    CHECK(editor.Bodies() == 2u);

    editor.Command(session % 2 == 0 ? "play.toggle" : "play.stop");
    CHECK(editor.Document().Play() == PlayMode::Editing);
    CHECK(editor.Bodies() == 0u);
    CHECK(editor.Blob() == before);
    CHECK(editor.Height(low) == 5.0f);
    CHECK(editor.Height(high) == 20.0f);
    CHECK(editor.History().Position() == position);
    const auto selected = editor.Get<SelectionService>().Ids();
    REQUIRE(selected.size() == 2u);
    CHECK(selected[0] == high);
    CHECK(selected[1] == low);
    editor.Steps(2);
    CHECK(editor.Blob() == before);
  }
  CHECK(editor.Document().Generation() == generation);

  // The history from before goes on.
  editor.Command("edit.undo");
  CHECK(editor.World().IsValid(editor.At(gone)));
  editor.Command("edit.redo");
  CHECK(editor.Blob() == before);
}

TEST_CASE("play: pause, single steps and going on") {
  Editor editor;
  const EditId box = editor.CreateBox("Box", {0.0f, 100.0f, 0.0f});
  CHECK_FALSE(editor.Get<PlaySession>().SetPaused(true));
  CHECK_FALSE(editor.Get<PlaySession>().Step());
  CHECK_FALSE(editor.Get<CommandRegistry>().IsEnabled(editor.app, "play.step"));

  editor.Command("play.toggle");
  editor.Steps(5);
  CHECK_FALSE(editor.Get<PlaySession>().Step()); // not paused
  editor.Command("play.pause");
  CHECK(editor.Document().Play() == PlayMode::Paused);
  f32 height = editor.Height(box);
  editor.Steps(5);
  CHECK(editor.Height(box) == height);
  for (int i = 0; i < 3; ++i) {
    editor.Command("play.step");
    CHECK(editor.Height(box) < height);
    height = editor.Height(box);
    editor.Steps(1);
    CHECK(editor.Height(box) == height);
  }
  editor.Command("play.pause");
  CHECK(editor.Document().Play() == PlayMode::Playing);
  editor.Steps(1);
  CHECK(editor.Height(box) < height);
  editor.Command("play.pause");
  editor.Command("play.stop");
  CHECK(editor.Height(box) == 100.0f);
}

TEST_CASE("play: changes made while playing are not kept") {
  Editor editor;
  const EditId kept = editor.Create("Kept");
  editor.History().MarkSaved();
  const std::vector<u8> before = editor.Blob();
  editor.Command("play.toggle");
  CHECK_FALSE(editor.Document().IsDirty());
  const EditId made = editor.Create("Made while playing");
  CHECK(editor.History().CanUndo());
  editor.Get<SelectionService>().Set(kept);
  editor.Command("edit.delete");
  CHECK_FALSE(editor.World().IsValid(editor.At(kept)));
  editor.Get<SelectionService>().Set(made);
  editor.Get<SelectionService>().Add(kept);
  editor.Steps(2);
  CHECK_FALSE(editor.Document().IsDirty());
  editor.Command("play.stop");
  CHECK(editor.Blob() == before);
  CHECK_FALSE(editor.Document().IsDirty());
  CHECK(editor.World().IsValid(editor.At(kept)));
  CHECK_FALSE(editor.At(made).IsValid());
  REQUIRE(editor.Get<SelectionService>().Ids().size() == 1u);
  CHECK(editor.Get<SelectionService>().Primary() == kept);

  // Ids given while playing are not given again.
  CHECK(editor.Create("Next") != made);
}

TEST_CASE("play: the save commands wait until it stops") {
  const fs::path file = Scratch("save_command") / "box.scene.json";
  Editor editor;
  editor.CreateBox("Box", {0.0f, 5.0f, 0.0f});
  Require(editor.Document().SaveAs(Utf8(file)));
  const EditId more = editor.Create("More");
  editor.Command("play.toggle");
  for (const char *id : {"scene.save", "scene.save_as"}) {
    if (editor.Get<CommandRegistry>().IsEnabled(editor.app, id)) {
      editor.Command(id);
    }
    CHECK(editor.Document().Play() == PlayMode::Playing);
    CHECK(editor.Document().IsDirty());
  }
  REQUIRE(editor.notices.Active().size() == 1u);
  CHECK(editor.notices.Active().front().level == NoticeLevel::Info);
  editor.Command("play.stop");
  editor.Command("scene.save");
  CHECK_FALSE(editor.Document().IsDirty());
  CHECK(editor.At(more).IsValid());
}

TEST_CASE("play: files end the session first") {
  const fs::path dir = Scratch("files");
  const std::string file = Utf8(dir / "box.scene.json");
  Editor editor;
  const EditId box = editor.CreateBox("Box", {0.0f, 5.0f, 0.0f});
  editor.Command("play.toggle");
  editor.Steps(30);
  Require(editor.Document().SaveAs(file));
  CHECK(editor.Document().Play() == PlayMode::Editing);
  CHECK(editor.Height(box) == 5.0f);
  CHECK(editor.Bodies() == 0u);

  // The file has the edited scene and not the falling one.
  editor.Command("play.toggle");
  editor.Steps(30);
  CHECK_FALSE(editor.Document().Open(Utf8(dir / "missing.scene.json")));
  CHECK(editor.Document().Play() == PlayMode::Playing);
  Require(editor.Document().Open(file));
  CHECK(editor.Document().Play() == PlayMode::Editing);
  const auto roots = editor.Document().Roots();
  REQUIRE(roots.size() == 1u);
  CHECK(editor.World().Get<ecs::TransformComponent>(roots[0]).position.y == 5.0f);

  editor.Command("play.toggle");
  editor.Get<SceneDocument>().New();
  CHECK(editor.Document().Play() == PlayMode::Editing);
  CHECK(editor.World().EntityCount() == 0u);

  editor.Command("play.toggle");
  editor.Get<FileActions>().CreateProject(Utf8(dir / "game"));
  CHECK(editor.project.IsOpen());
  CHECK(editor.Document().Play() == PlayMode::Editing);
  editor.Command("play.toggle"); // the destructor stops it
}

TEST_CASE("play: a start that fails changes nothing") {
  struct Lost final : ecs::System {
    ecs::SystemDescription Describe() const override {
      return {.name = "test.lost", .after = {"test.nothing"}};
    }
    void Execute(ecs::SystemContext &) override {}
  };
  Editor editor;
  editor.CreateBox("Box", {0.0f, 5.0f, 0.0f});
  const std::vector<u8> before = editor.Blob();
  const ModuleId owner = editor.app.AllocateModuleId();
  {
    const ModuleScope scope(owner);
    REQUIRE(editor.Get<ecs::EcsRuntime>().RegisterSystem(std::make_unique<Lost>()));
  }
  CHECK_FALSE(editor.Get<PlaySession>().Start());
  CHECK(editor.Document().Play() == PlayMode::Editing);
  CHECK(editor.History().CanUndo());
  CHECK(editor.Blob() == before);
  editor.Get<ecs::EcsRuntime>().UnregisterModule(owner);
  Require(editor.Get<PlaySession>().Start());
  CHECK_FALSE(editor.Get<PlaySession>().Start());
  CHECK(editor.Document().Play() == PlayMode::Playing);
}

TEST_CASE("play: starting and stopping a thousand entities") {
  using Clock = std::chrono::steady_clock;
  Editor editor;
  for (int i = 0; i < 1000; ++i) {
    editor.CreateBox("Box", {static_cast<f32>(i % 40) * 2.0f, 5.0f, static_cast<f32>(i / 40)});
  }
  const auto begin = Clock::now();
  Require(editor.Get<PlaySession>().Start());
  const auto playing = Clock::now();
  editor.Steps(1);
  const auto stepped = Clock::now();
  editor.Get<PlaySession>().Stop();
  const auto end = Clock::now();
  const auto ms = [](auto a, auto b) {
    return std::chrono::duration<f64, std::milli>(b - a).count();
  };
  MESSAGE("start ", ms(begin, playing), " ms, first step ", ms(playing, stepped), " ms, stop ",
          ms(stepped, end), " ms");
  CHECK(editor.World().EntityCount() == 1000u);
}

TEST_CASE("game library: reading game.json") {
  const auto plain = ParseGameFile(R"({"library": "build/game.dll"})");
  REQUIRE(plain);
  CHECK(plain->library == "build/game.dll");
  const auto portable = ParseGameFile(R"({"library": "build/game"})");
  REQUIRE(portable);
#if defined(_WIN32)
  CHECK(portable->library == "build/game.dll");
#elif defined(__APPLE__)
  CHECK(portable->library == "build/game.dylib");
#else
  CHECK(portable->library == "build/game.so");
#endif
  CHECK(plain->build.empty());
  const auto built = ParseGameFile(
      R"({"library": "a.dll", "build": [["cmake", "--preset", "dev"], ["ninja", ""]]})");
  REQUIRE(built);
  CHECK(built->build == std::vector<GameCommand>{{"cmake", "--preset", "dev"}, {"ninja", ""}});
  for (const char *build :
       {"3", R"("make")", R"(["make"])", "[[]]", "[[1]]", R"([[""]])", R"([["make", 2]])"}) {
    CAPTURE(build);
    const auto bad = ParseGameFile(std::string(R"({"library": "a.dll", "build": )") + build + "}");
    REQUIRE_FALSE(bad);
    CHECK(bad.error().category == ErrorCategory::ParseFailure);
    CHECK(bad.error().message.find("build") != std::string::npos);
  }
  for (const char *bad :
       {"", "[]", "{}", R"({"library": 3})", R"({"library": ""})", R"({"library": "C:/game.dll"})",
        R"({"library": "../game"})", R"({"library": "build/../../game"})",
        R"({"library": "build\\..\\..\\game"})", R"({"library": "/game"})",
        R"({"library": "\\\\host\\game"})"}) {
    CAPTURE(bad);
    CHECK_FALSE(ParseGameFile(bad));
  }
}

TEST_CASE("game library: an editor with a static engine says why it loads none" *
          doctest::skip(kCanLoadGameLibraries)) {
  const fs::path dir = Scratch("library_static");
  Editor editor;
  auto &game = editor.Get<GameLibrary>();
  editor.Get<FileActions>().CreateProject(Utf8(dir / "game"));
  Write(dir / "game" / "game.json", R"({"library": "game.dll"})");
  editor.Get<FileActions>().OpenProject(Utf8(dir / "game"));
  game.Update(1.0f);
  std::error_code ec;
  fs::copy_file(PathFromUtf8<fs::path>(EDITOR_TEST_GAME_1), dir / "game" / "game.dll",
                fs::copy_options::overwrite_existing, ec);
  REQUIRE_FALSE(ec);
  const VoidResult loaded = game.Load();
  REQUIRE_FALSE(loaded.has_value());
  CHECK(loaded.error().message.contains("shared Mosaic SDK"));
  CHECK_FALSE(game.IsLoaded());
}

TEST_CASE("game library: asking, loading, reloading and a build that fails" *
          doctest::skip(!kCanLoadGameLibraries)) {
  const fs::path dir = Scratch("library");
  Editor editor;
  auto &game = editor.Get<GameLibrary>();
  const auto put = [&](const char *built) {
    std::error_code ec;
    fs::copy_file(PathFromUtf8<fs::path>(built), dir / "game" / "game.dll",
                  fs::copy_options::overwrite_existing, ec);
    REQUIRE_FALSE(ec);
  };
  const auto look = [&] { game.Update(1.0f); };

  look();
  CHECK_FALSE(game.IsNamed());
  CHECK_FALSE(game.Load());
  editor.Get<FileActions>().CreateProject(Utf8(dir / "game"));
  Write(dir / "game" / "game.json", R"({"library": "game.dll"})");
  editor.Get<FileActions>().OpenProject(Utf8(dir / "game"));
  look();
  CHECK(game.IsNamed());
  CHECK_FALSE(game.NeedsAnswer()); // nothing is built yet
  put(EDITOR_TEST_GAME_1);
  look();
  CHECK(game.NeedsAnswer());
  look();
  look();
  CHECK_FALSE(game.IsLoaded()); // not without permission
  game.Answer(false);
  look();
  look();
  CHECK_FALSE(game.IsLoaded());
  CHECK_FALSE(game.NeedsAnswer());

  Require(game.Load());
  CHECK(game.IsLoaded());
  const serialize::ComponentTypeDesc *type =
      editor.Get<serialize::TypeRegistry>().Find("game.spinner");
  REQUIRE(type != nullptr);
  const EditId spinner = editor.Create("Spinner");
  Require(editor.History().Execute(MakeAddComponent(editor.Context(), spinner, "game.spinner")));
  const auto turns = [&](const char *field) -> i64 {
    const auto *desc = editor.Get<serialize::TypeRegistry>().Find("game.spinner");
    REQUIRE(desc != nullptr);
    if (desc == nullptr) {
      return -1;
    }
    const auto form = desc->write_json(editor.World(), editor.At(spinner));
    REQUIRE(form.has_value());
    if (!form) {
      return -1;
    }
    const auto value = form->Find(field);
    return value ? value->AsI64().value_or(-1) : -1;
  };
  editor.Command("play.toggle");
  editor.Steps(4);
  CHECK(turns("turns") == 4);

  // A new build waits until the scene no longer plays.
  put(EDITOR_TEST_GAME_2);
  look();
  look();
  CHECK(turns("extra") == -1);
  editor.Command("play.stop");
  CHECK(turns("turns") == 0);
  const u64 revision = editor.Document().WorldRevision();
  look();
  look();
  CHECK(editor.Document().WorldRevision() > revision);
  CHECK(turns("extra") == 7);
  editor.Command("play.toggle");
  editor.Steps(4);
  CHECK(turns("turns") == 8);

  // Loading by hand ends the session, and a build that fails leaves the old one.
  put(EDITOR_TEST_GAME_3);
  CHECK_FALSE(game.Load());
  CHECK(editor.Document().Play() == PlayMode::Editing);
  CHECK(game.IsLoaded());
  CHECK(turns("turns") == 0);
  CHECK(turns("extra") == 7);
  editor.Command("play.toggle");
  editor.Steps(1);
  CHECK(turns("turns") == 2);
  editor.Command("play.stop");

  // The history still works on the component after its type was exchanged.
  editor.Command("edit.undo");
  CHECK_FALSE(editor.Get<serialize::TypeRegistry>()
                  .Find("game.spinner")
                  ->has(editor.World(), editor.At(spinner)));
  editor.Command("edit.redo");
  CHECK(turns("extra") == 7);

  editor.History().MarkSaved(); // or closing would ask
  editor.Command("project.close");
  look();
  CHECK_FALSE(game.IsLoaded());
  CHECK(editor.Get<serialize::TypeRegistry>().Find("game.spinner") == nullptr);
  editor.Command("play.toggle");
  editor.Steps(1);
}

TEST_CASE("game build: output that arrives in pieces") {
  OutputLog log;
  const std::string bytes = "one\r\n\x1b[1;31mfile.cpp:3:1: error: no\x1b[0m\n"
                            "\x1b]0;title\x07x.cpp(2): warning C4100: unused\n"
                            "10%\r100%\n\xC3\xA9 \xFF\xC3\nerror_handler.cpp\n";
  for (const char byte : bytes) {
    log.Append({&byte, 1u});
  }
  log.Append("tail");
  const auto &lines = log.Lines();
  REQUIRE(lines.size() == 6u); // the open line is not listed yet
  CHECK(lines[0].text == "one");
  CHECK(lines[1].text == "file.cpp:3:1: error: no");
  CHECK(lines[1].kind == OutputKind::Error);
  CHECK(lines[2].text == "x.cpp(2): warning C4100: unused");
  CHECK(lines[2].kind == OutputKind::Warning);
  CHECK(lines[3].text == "100%");
  CHECK(lines[4].text == "\xC3\xA9 \xEF\xBF\xBD\xEF\xBF\xBD");
  CHECK(lines[5].kind == OutputKind::Plain);
  log.Finish();
  CHECK(log.Lines().back().text == "tail");

  log.Append(std::string(OutputLog::kMaxLineBytes + 1u, 'a') + "\n");
  CHECK(log.Lines().back().text == "a");
  for (size_t i = 0u; i < OutputLog::kMaxLines + 5u; ++i) {
    log.Append(std::to_string(i) + "\n");
  }
  CHECK(log.Lines().size() == OutputLog::kMaxLines);
  CHECK(log.Lines().front().text == "5");
  log.Clear();
  CHECK(log.Text().empty());
}

namespace {

constexpr const char *kCmake = EDITOR_TEST_CMAKE;

// A JSON list of commands, each cmake with the given arguments.
std::string Commands(const std::vector<std::vector<std::string>> &commands) {
  std::string json = "[";
  for (const auto &arguments : commands) {
    json += std::string(json.size() > 1u ? "," : "") + "[\"" + kCmake + "\"";
    for (const std::string &argument : arguments) {
      json += ",\"" + argument + "\"";
    }
    json += "]";
  }
  return json + "]";
}

/// An editor with an open project whose game.json has these build commands.
struct Building : Editor {
  fs::path dir;

  Building(const char *name, const std::string &commands, const std::string &library = "game.dll") {
    dir = Scratch(name) / "game";
    Get<FileActions>().CreateProject(Utf8(dir));
    Write(dir / "game.json", "{\"library\": \"" + library + "\", \"build\": " + commands + "}");
    Get<FileActions>().OpenProject(Utf8(dir));
    Frame();
  }
  GameBuild &Build() { return Get<GameBuild>(); }
  GameLibrary &Game() { return Get<GameLibrary>(); }
  void Frame() {
    Game().Update(1.0f);
    Build().Update();
  }
  void Allow() {
    Command("game.build");
    REQUIRE(Game().NeedsAnswer());
    Game().Answer(true);
    Frame();
  }
  void Finish() {
    const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(4);
    while (Build().IsRunning() && std::chrono::steady_clock::now() < end) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      Frame();
    }
    REQUIRE_FALSE(Build().IsRunning());
  }
  std::string Text() { return Build().Output().Text(); }
};

} // namespace

TEST_CASE("game build: needs permission, once") {
  Building editor("permission", Commands({{"-E", "touch", "ran"}}));
  editor.Command("game.build");
  CHECK(editor.Game().NeedsAnswer()); // although nothing is built yet
  editor.Frame();
  CHECK_FALSE(editor.Build().IsRunning());
  editor.Game().Answer(false);
  editor.Frame();
  editor.Command("game.build");
  CHECK_FALSE(editor.Game().NeedsAnswer());
  CHECK_FALSE(editor.Build().IsRunning());
  CHECK_FALSE(fs::exists(editor.dir / "ran"));

  CHECK_FALSE(editor.Game().Load()); // no library yet, but it is the permission
  editor.Command("game.build");
  CHECK(editor.Build().IsRunning());
  editor.Finish();
  CHECK(fs::exists(editor.dir / "ran"));
}

TEST_CASE("game build: other commands need permission again") {
  Building editor("permission_again", Commands({{"-E", "touch", "first"}}));
  editor.Allow();
  editor.Finish();
  CHECK(fs::exists(editor.dir / "first"));

  const std::string other = Commands({{"-E", "touch", "second_file"}});
  Write(editor.dir / "game.json", "{\"library\": \"game.dll\", \"build\": " + other + "}");
  editor.Frame();
  editor.Command("game.build");
  CHECK_FALSE(editor.Build().IsRunning());
  CHECK(editor.Game().NeedsAnswer());
  CHECK_FALSE(fs::exists(editor.dir / "second_file"));
  editor.Game().Answer(true);
  editor.Frame();
  editor.Finish();
  CHECK(fs::exists(editor.dir / "second_file"));

  // The commands from before are still allowed.
  Write(editor.dir / "game.json",
        "{\"library\": \"game.dll\", \"build\": " + Commands({{"-E", "touch", "first"}}) + "}");
  editor.Frame();
  CHECK_FALSE(editor.Game().NeedsAnswer());
  editor.Command("game.build");
  CHECK(editor.Build().IsRunning());
  editor.Finish();
}

TEST_CASE("build output: the places that lines name") {
  using Place = std::optional<SourcePlace>;
  CHECK(FindSourcePlace("D:/game/src/main.cpp:12:5: error: no") ==
        Place({"D:/game/src/main.cpp", 12u}));
  CHECK(FindSourcePlace("../../src/a b.hpp:7: note: here") == Place({"../../src/a b.hpp", 7u}));
  CHECK(FindSourcePlace("C:\\game\\main.cpp(31): error C2065: 'x'") ==
        Place({"C:\\game\\main.cpp", 31u}));
  CHECK(FindSourcePlace("water.slang(42,9): error 30015") == Place({"water.slang", 42u}));
  CHECK(FindSourcePlace("In file included from src/game.cpp:3:") == Place({"src/game.cpp", 3u}));
  CHECK(FindSourcePlace("CMake Error at CMakeLists.txt:14 (find_package):") ==
        Place({"CMakeLists.txt", 14u}));
  for (const char *none :
       {"", "ninja: build stopped", "[3/14] Building CXX object game.cpp.obj", "12:34:56 done",
        "version 1.2:3: no", "main.cpp: error", "main.cpp:0: error", "main.cpp:99999999999: x",
        "see https://example.com:80/x"})
    CHECK_FALSE_MESSAGE(FindSourcePlace(none), none);
}

TEST_CASE("build output: a click on a line opens the place it names") {
  const fs::path directory = fs::path(EDITOR_TEST_TMP) / "output_click";
  fs::create_directories(directory / "src");
  std::ofstream(directory / "src" / "game.cpp") << "int x\n";
  OutputLog log;
  log.Add("nothing to open here", OutputKind::Plain);
  log.Add("src/game.cpp:12:5: error: expected ';'", OutputKind::Error);
  log.Add("src/gone.cpp:3:1: error: no such file", OutputKind::Error);

  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  io.DisplaySize = ImVec2(1000.0f, 700.0f);
  OutputWindow window;
  window.SetOpen(true);
  const ThemeTokens theme;
  const std::vector<std::string> directories{directory.generic_string()};
  const auto frame = [&] {
    ImGui::NewFrame();
    auto clicked = window.Draw(theme, nullptr, log, directories);
    ImGui::EndFrame();
    return clicked;
  };
  frame();
  frame();
  const ImGuiWindow *lines = nullptr;
  for (const ImGuiWindow *found : ImGui::GetCurrentContext()->Windows) {
    if ((found->Flags & ImGuiWindowFlags_ChildWindow) != 0)
      lines = found;
  }
  REQUIRE(lines != nullptr);
  const auto click = [&](int line) {
    const f32 pitch = ImGui::GetFontSize() + 1.0f;
    io.AddMousePosEvent(lines->InnerRect.Min.x + lines->WindowPadding.x + 20.0f,
                        lines->InnerRect.Min.y + lines->WindowPadding.y +
                            (static_cast<f32>(line) + 0.5f) * pitch);
    frame();
    frame(); // ImGui knows what the mouse is over from the frame before
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    auto clicked = frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    return clicked;
  };
  CHECK_FALSE(click(0));
  const auto place = click(1);
  REQUIRE(place);
  CHECK(place->line == 12u);
  CHECK(fs::equivalent(place->file, directory / "src" / "game.cpp"));
  CHECK_FALSE(click(2)); // the file is not there
  ImGui::DestroyContext();
}

TEST_CASE("game build: the commands run in order in the project") {
  Building editor("order", Commands({{"-E", "touch", "first"},
                                     {"-E", "copy", "first", "second"},
                                     {"-E", "echo", "last words"}}));
  editor.Allow();
  editor.Finish();
  CHECK(fs::exists(editor.dir / "second"));
  CHECK_FALSE(editor.Build().TakeFailure());
  const std::string text = editor.Text();
  CHECK(text.find("-E touch first") < text.find("-E copy first second"));
  CHECK(text.find("\nlast words\n") != std::string::npos);
  REQUIRE_FALSE(editor.notices.Active().empty());
  CHECK(editor.notices.Active().back().level == NoticeLevel::Success);
}

TEST_CASE("game build: it stops at the first command that fails or cannot start") {
  for (const std::string &first :
       {Commands({{"-E", "false"}}), std::string(R"([["no-such-program-here"]])")}) {
    CAPTURE(first);
    const std::string rest = Commands({{"-E", "touch", "never"}});
    Building editor("failing", first.substr(0u, first.size() - 1u) + "," + rest.substr(1u));
    editor.Allow();
    editor.Finish();
    CHECK(editor.Build().TakeFailure());
    CHECK_FALSE(editor.Build().TakeFailure());
    CHECK_FALSE(fs::exists(editor.dir / "never"));
    CHECK(editor.Build().Output().Lines().back().kind == OutputKind::Error);
    CHECK(editor.notices.Active().back().level == NoticeLevel::Error);
  }
}

TEST_CASE("game build: a build keeps the commands it started with") {
  for (const bool valid : {true, false}) {
    CAPTURE(valid);
    Building editor(
        "changed",
        Commands({{"-E", "touch", "first"}, {"-E", "sleep", "1"}, {"-E", "touch", "last"}}));
    editor.Allow();
    for (int i = 0; i < 2000 && !fs::exists(editor.dir / "first"); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      editor.Frame();
    }
    REQUIRE(editor.Build().IsRunning());
    // The library follows the file at once, while the second command still runs.
    Write(editor.dir / "game.json", valid ? R"({"library": "game.dll", "build": []})" : "{");
    editor.Frame();
    CHECK(editor.Game().BuildCommands().empty());
    CHECK(editor.Build().IsRunning());
    editor.Finish();
    CHECK(fs::exists(editor.dir / "last"));
    CHECK_FALSE(editor.Build().TakeFailure());
  }
}

TEST_CASE("game build: stopping and changing the project end all it started") {
  for (const bool change : {false, true}) {
    CAPTURE(change);
    Building editor("stopping", Commands({{"-P", "outer.cmake"}, {"-E", "touch", "never"}}));
    // The program that would write the file is a child of the one the editor starts.
    Write(editor.dir / "inner.cmake",
          "file(WRITE started \"\")\nexecute_process(COMMAND ${CMAKE_COMMAND} -E sleep 3)\n"
          "file(WRITE late \"\")\n");
    Write(editor.dir / "outer.cmake", "execute_process(COMMAND ${CMAKE_COMMAND} -P inner.cmake)\n");
    editor.Allow();
    for (int i = 0; i < 2000 && !fs::exists(editor.dir / "started"); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      editor.Frame();
    }
    REQUIRE(fs::exists(editor.dir / "started"));
    CHECK(editor.Build().IsRunning());
    // The notice outlasts its lifetime while the build runs.
    for (int i = 0; i < 4; ++i) {
      editor.notices.Update(0.6f * Notifications::kLifetimeSeconds);
      editor.Frame();
    }
    REQUIRE(editor.notices.Active().size() >= 1u);
    CHECK(editor.notices.Active().back().title == "Building the game");
    if (change) {
      editor.Command("project.close");
      editor.Frame();
    } else {
      editor.Command("game.build");
    }
    CHECK_FALSE(editor.Build().IsRunning());
    CHECK_FALSE(editor.Build().TakeFailure());
    std::this_thread::sleep_for(std::chrono::seconds(4));
    CHECK_FALSE(fs::exists(editor.dir / "late"));
    CHECK_FALSE(fs::exists(editor.dir / "never"));
  }
}

TEST_CASE("game build: a change of game.json does not reach the build that runs") {
  for (const std::string &changed :
       {std::string("{"), std::string(R"({"library": "game.dll"})"),
        R"({"library": "game.dll", "build": )" + Commands({{"-E", "touch", "other"}}) + "}"}) {
    CAPTURE(changed);
    Building editor(
        "changing",
        Commands({{"-P", "wait.cmake"}, {"-E", "touch", "second"}, {"-E", "touch", "third"}}));
    Write(editor.dir / "wait.cmake",
          "file(WRITE started \"\")\nwhile(NOT EXISTS \"${CMAKE_CURRENT_LIST_DIR}/go\")\n"
          "  execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 0.05)\nendwhile()\n");
    editor.Allow();
    for (int i = 0; i < 2000 && !fs::exists(editor.dir / "started"); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      editor.Frame();
    }
    REQUIRE(fs::exists(editor.dir / "started"));
    Write(editor.dir / "game.json", changed);
    editor.Frame();
    CHECK(editor.Game().BuildCommands().size() < 2u);
    CHECK(editor.Build().IsRunning());
    Write(editor.dir / "go", "");
    editor.Finish();
    CHECK_FALSE(editor.Build().TakeFailure());
    CHECK(fs::exists(editor.dir / "second"));
    CHECK(fs::exists(editor.dir / "third"));
    CHECK_FALSE(fs::exists(editor.dir / "other"));
  }
}

TEST_CASE("game build: nothing starts when the commands are gone by the time of the answer") {
  Building editor("withdrawn", Commands({{"-E", "touch", "ran"}}));
  fs::copy_file(EDITOR_TEST_GAME_1, editor.dir / "game.dll");
  editor.Command("game.build");
  Write(editor.dir / "game.json", R"({"library": "game.dll"})");
  editor.Frame();
  REQUIRE(editor.Game().NeedsAnswer());
  editor.Game().Answer(true);
  editor.Frame();
  CHECK_FALSE(editor.Build().IsRunning());
  CHECK_FALSE(fs::exists(editor.dir / "ran"));
}

TEST_CASE("game build: a project compiles its library and the editor loads it" *
          doctest::skip(!kCanLoadGameLibraries)) {
  const auto quoted = [](const char *value) { return std::string("-D") + value; };
  Building editor("compile",
                  Commands({{"-S", ".", "-B", "out", "-G", "Ninja",
                             quoted("CMAKE_BUILD_TYPE=" EDITOR_TEST_BUILD_TYPE),
                             quoted("CMAKE_CXX_COMPILER=" EDITOR_TEST_COMPILER),
                             quoted("CMAKE_PREFIX_PATH=" EDITOR_TEST_PREFIX_PATH)},
                            {"--build", "out"}}),
                  "out/game.dll");
  Write(editor.dir / "CMakeLists.txt",
        "cmake_minimum_required(VERSION 3.25)\n"
        "project(game CXX)\n"
        "find_package(Mosaic 0.3 CONFIG REQUIRED COMPONENTS app ecs modules serialize)\n"
        "add_library(game MODULE \"" EDITOR_TEST_GAME_SOURCE "\")\n"
        "set_target_properties(game PROPERTIES PREFIX \"\" SUFFIX .dll)\n"
        "target_compile_features(game PRIVATE cxx_std_23)\n"
        "target_compile_definitions(game PRIVATE PLAY_GAME_REVISION=1)\n"
        "target_compile_options(game PRIVATE -fno-exceptions -fno-rtti)\n"
        "target_link_libraries(game PRIVATE mosaic::build_config mosaic::app mosaic::ecs\n"
        "  mosaic::modules mosaic::serialize)\n");
  editor.Allow();
  editor.Finish();
  INFO(editor.Text());
  REQUIRE_FALSE(editor.Build().TakeFailure());
  for (int i = 0; i < 3; ++i) {
    editor.Frame();
  }
  CHECK(editor.Game().IsLoaded());
  CHECK(editor.Get<serialize::TypeRegistry>().Find("game.spinner") != nullptr);
}

TEST_CASE("modular game project: scaffolded modules compile and hot-reload in the editor" *
          doctest::skip(!kCanLoadGameLibraries)) {
  const fs::path dir = Scratch("modular") / "game";
  Editor editor;
  editor.Get<FileActions>().CreateProject(Utf8(dir));
  ProjectConfig cfg = editor.project.Config();
  cfg.source_dir = "source";
  Require(editor.project.SaveConfig(cfg));

  Require(
      CreateProjectModule(editor.project, {.name = "core_stats",
                                           .id = "game.core_stats",
                                           .include_component = true,
                                           .include_system = false,
                                           .initialize_code_project = true,
                                           .code_options = {.sdk_prefix = EDITOR_TEST_PREFIX_PATH}})
              .has_value()
          ? VoidResult{}
          : VoidResult(std::unexpected(Error{ErrorCategory::Unknown, "core_stats failed"})));
  Require(CreateProjectModule(editor.project, {.name = "combat",
                                               .id = "game.combat",
                                               .deps = {"game.core_stats"},
                                               .include_component = true,
                                               .include_system = true,
                                               .initialize_code_project = false})
                  .has_value()
              ? VoidResult{}
              : VoidResult(std::unexpected(Error{ErrorCategory::Unknown, "combat failed"})));
  Require(CreateCppFile(editor.project, {.stem = "DamageMath",
                                         .directory = "source/modules/combat",
                                         .namespace_name = "game::combat",
                                         .tmpl = CppFileTemplate::SourceAndHeader})
                  .has_value()
              ? VoidResult{}
              : VoidResult(std::unexpected(Error{ErrorCategory::Unknown, "DamageMath failed"})));

  // GameLibrary detects newly created game.json without reopening the project.
  auto &game = editor.Get<GameLibrary>();
  auto &build = editor.Get<GameBuild>();
  const auto frame = [&] {
    game.Update(1.0f);
    build.Update();
  };
  const auto finish = [&] {
    const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(4);
    while (build.IsRunning() && std::chrono::steady_clock::now() < end) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      frame();
    }
    REQUIRE_FALSE(build.IsRunning());
  };

  frame();
  REQUIRE(game.IsNamed());
  editor.Command("game.build");
  REQUIRE(game.NeedsAnswer());
  game.Answer(true);
  frame();
  finish();
  INFO(build.Output().Text());
  REQUIRE_FALSE(build.TakeFailure());
  for (int i = 0; i < 3; ++i) {
    frame();
  }
  REQUIRE(game.IsLoaded());
  CHECK(editor.Get<serialize::TypeRegistry>().Find("game.core_stats.state") != nullptr);
  CHECK(editor.Get<serialize::TypeRegistry>().Find("game.combat.state") != nullptr);

  // Disable combat, rebuild, and verify hot reload drops combat while keeping core_stats.
  Require(SetProjectModuleEnabled(editor.project, "combat", false));
  editor.Command("game.build");
  finish();
  INFO(build.Output().Text());
  REQUIRE_FALSE(build.TakeFailure());
  for (int i = 0; i < 3; ++i) {
    frame();
  }
  CHECK(game.IsLoaded());
  CHECK(editor.Get<serialize::TypeRegistry>().Find("game.core_stats.state") != nullptr);
  CHECK(editor.Get<serialize::TypeRegistry>().Find("game.combat.state") == nullptr);

  // The same modules in a program of their own, which reads a component of theirs from the scene.
  Write(dir / "assets" / "scenes" / "start.scene.json",
        R"({"schema_version": 1, "entities": [
             {"name": "Crate", "components": {"game.core_stats.state": {}}}]})");
  Require(SetStartupScene(editor.project, "assets/scenes/start.scene.json"));
  const std::string output = (dir / "build" / "dev" / "standalone").generic_string();
  const auto run = [](const std::string &in, const char *argument) {
    return std::vector<std::string>{"-E",         "chdir",          in,      in + "/standalone",
                                    "--headless", "--max-frames=5", argument};
  };
  const auto build_with = [&](const std::string &commands) {
    Write(dir / "game.json", "{\"library\": \"build/dev/game\", \"build\": " + commands + "}");
    frame();
    editor.Command("game.build");
    if (game.NeedsAnswer()) {
      game.Answer(true);
      frame();
    }
    finish();
  };
  const std::vector<std::string> make{"--build", "build/dev", "--target", "standalone"};
  build_with(Commands({make, run(output, "--target-fps=0")}));
  INFO(build.Output().Text());
  CHECK_FALSE(build.TakeFailure());
  CHECK(fs::is_regular_file(dir / "build/dev/standalone/content/engine/pack.json"));
  CHECK(fs::is_regular_file(dir /
                            "build/dev/standalone/content/project/assets/scenes/start.scene.json"));
  // The folder to give to others.
  const std::string dist = (dir / "dist").generic_string();
  build_with(Commands({{"--install", "build/dev", "--prefix", dist}, run(dist, "--target-fps=0")}));
  INFO(build.Output().Text());
  CHECK_FALSE(build.TakeFailure());
  CHECK(fs::is_regular_file(dir / "dist/content/project/assets/scenes/start.scene.json"));
  CHECK_FALSE(fs::exists(dir / "dist/content/project/game.json"));
  CHECK(fs::is_regular_file(dir / "dist/licenses/mosaic/LICENSE"));
  // The exit code of the program is the check above, so it has to be able to fail.
  build_with(Commands({make, run(output, "--scene=assets/scenes/none.scene.json")}));
  CHECK(build.TakeFailure());
}
