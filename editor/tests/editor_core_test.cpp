// Undo history, selection, entity identity and the command registry.
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <mosaic/app/app.hpp>
#include <mosaic/scene/scene.hpp>
#include <mosaic/serialize/world_serializer.hpp>

#include "editor_core_fixture.hpp"
#include "modules/editor_core/log_store.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/fuzzy_match.hpp"

namespace {

using namespace test;

// Appends a letter to a string; equal nonzero keys merge.
class Append final : public EditCommand {
public:
  Append(std::string &text, char letter, u64 key = 0u, bool *fail = nullptr)
      : text_(text), added_(1, letter), key_(key), fail_(fail) {}
  std::string_view Label() const noexcept override { return added_; }
  VoidResult Apply() override {
    if (fail_ && *fail_) {
      return std::unexpected(Error{ErrorCategory::Unknown, "told to fail"});
    }
    text_ += added_;
    return {};
  }
  VoidResult Revert() override {
    if (fail_ && *fail_) {
      return std::unexpected(Error{ErrorCategory::Unknown, "told to fail"});
    }
    text_.resize(text_.size() - added_.size());
    return {};
  }
  u64 MergeKey() const noexcept override { return key_; }
  bool MergeWith(const EditCommand &next) override {
    added_ += static_cast<const Append &>(next).added_;
    return true;
  }

private:
  std::string &text_;
  std::string added_;
  u64 key_;
  bool *fail_;
};

std::unique_ptr<EditCommand> Letter(std::string &text, char letter, u64 key = 0u) {
  return std::make_unique<Append>(text, letter, key);
}

} // namespace

TEST_CASE("undo stack: history, redo dropping and the save point") {
  std::string text;
  UndoStack stack;
  CHECK_FALSE(stack.IsDirty());
  CHECK_FALSE(stack.Undo());
  CHECK_FALSE(stack.Redo());
  CHECK(stack.UndoLabel().empty());

  REQUIRE(stack.Execute(Letter(text, 'a')));
  REQUIRE(stack.Execute(Letter(text, 'b')));
  CHECK(stack.IsDirty());
  stack.MarkSaved();
  CHECK_FALSE(stack.IsDirty());
  REQUIRE(stack.Undo());
  CHECK(stack.IsDirty());
  CHECK(stack.RedoLabel() == "b");
  REQUIRE(stack.Redo());
  CHECK_FALSE(stack.IsDirty());

  // A new command after undo drops the redo history and with it the save point.
  REQUIRE(stack.Undo());
  REQUIRE(stack.Execute(Letter(text, 'c')));
  CHECK_FALSE(stack.CanRedo());
  CHECK(stack.IsDirty());
  REQUIRE(stack.Undo());
  CHECK(text == "a");
  CHECK(stack.IsDirty());
  REQUIRE(stack.Undo());
  CHECK(stack.IsDirty());
}

TEST_CASE("undo stack: merging stays within an unsealed run") {
  std::string text;
  UndoStack stack;
  REQUIRE(stack.Execute(Letter(text, 'a', 7u)));
  REQUIRE(stack.Execute(Letter(text, 'b', 7u)));
  CHECK(stack.Count() == 1u);
  stack.Seal();
  REQUIRE(stack.Execute(Letter(text, 'c', 7u)));
  CHECK(stack.Count() == 2u);
  REQUIRE(stack.Execute(Letter(text, 'd', 8u)));
  REQUIRE(stack.Execute(Letter(text, 'e')));
  REQUIRE(stack.Execute(Letter(text, 'f')));
  CHECK(stack.Count() == 5u);

  // Undo ends the run too.
  REQUIRE(stack.Execute(Letter(text, 'g', 9u)));
  REQUIRE(stack.Undo());
  REQUIRE(stack.Redo());
  REQUIRE(stack.Execute(Letter(text, 'h', 9u)));
  CHECK(stack.Count() == 7u);

  // A merge must not move the saved state.
  REQUIRE(stack.Execute(Letter(text, 'i', 9u)));
  stack.MarkSaved();
  REQUIRE(stack.Execute(Letter(text, 'j', 9u)));
  CHECK(stack.IsDirty());
  REQUIRE(stack.Undo());
  CHECK_FALSE(stack.IsDirty());
  CHECK(text == "abcdefghi");
}

TEST_CASE("undo stack: the revision tells every state of the history apart") {
  std::string text;
  UndoStack stack(1u);
  std::vector<u64> seen{stack.Revision()};
  const auto changed = [&] {
    const bool is_new = !std::ranges::contains(seen, stack.Revision());
    seen.push_back(stack.Revision());
    return is_new;
  };
  REQUIRE(stack.Execute(Letter(text, 'a', 7u)));
  CHECK(changed());
  REQUIRE(stack.Execute(Letter(text, 'b', 7u))); // merges
  CHECK_FALSE(changed());
  REQUIRE(stack.Execute(Letter(text, 'c'))); // drops the first, so that the position stays
  CHECK(changed());
  REQUIRE(stack.Undo());
  CHECK(changed());
  CHECK_FALSE(stack.Undo());
  CHECK_FALSE(changed());
  REQUIRE(stack.Redo());
  CHECK(changed());
  stack.Clear();
  CHECK(changed());
}

TEST_CASE("undo stack: the limit drops old steps, also past the save point") {
  std::string text;
  UndoStack stack(2u);
  stack.MarkSaved();
  REQUIRE(stack.Execute(Letter(text, 'a')));
  REQUIRE(stack.Execute(Letter(text, 'b')));
  REQUIRE(stack.Undo());
  REQUIRE(stack.Undo());
  CHECK_FALSE(stack.IsDirty());
  REQUIRE(stack.Redo());
  REQUIRE(stack.Redo());

  REQUIRE(stack.Execute(Letter(text, 'c'))); // the saved state before 'a' is gone
  CHECK(stack.Count() == 2u);
  REQUIRE(stack.Undo());
  REQUIRE(stack.Undo());
  CHECK_FALSE(stack.CanUndo());
  CHECK(text == "a");
  CHECK(stack.IsDirty());

  // The save point shifts with the dropped steps.
  stack.Clear();
  CHECK_FALSE(stack.IsDirty());
  REQUIRE(stack.Execute(Letter(text, 'd')));
  stack.MarkSaved();
  REQUIRE(stack.Execute(Letter(text, 'e')));
  REQUIRE(stack.Execute(Letter(text, 'f')));
  REQUIRE(stack.Undo());
  REQUIRE(stack.Undo());
  CHECK_FALSE(stack.IsDirty());
}

TEST_CASE("undo stack: a failing command leaves the history where it was") {
  std::string text;
  bool fail = false;
  UndoStack stack;
  REQUIRE(stack.Execute(std::make_unique<Append>(text, 'a', 0u, &fail)));
  REQUIRE(stack.Execute(std::make_unique<Append>(text, 'b', 0u, &fail)));
  REQUIRE(stack.Undo());
  fail = true;
  CHECK_FALSE(stack.Execute(std::make_unique<Append>(text, 'c', 0u, &fail)));
  CHECK(stack.CanRedo());
  CHECK_FALSE(stack.Undo());
  CHECK_FALSE(stack.Redo());
  CHECK(stack.Position() == 1u);
  CHECK(text == "a");
}

TEST_CASE("a group is one step and leaves nothing behind when a part of it fails") {
  std::string text;
  bool fail = false;
  UndoStack undo;
  const auto group = [&] {
    std::vector<std::unique_ptr<EditCommand>> steps;
    steps.push_back(std::make_unique<Append>(text, 'a'));
    steps.push_back(std::make_unique<Append>(text, 'b', 0u, &fail));
    steps.push_back(std::make_unique<Append>(text, 'c'));
    return MakeGroup("Add letters", std::move(steps));
  };
  REQUIRE(undo.Execute(group()));
  CHECK(text == "abc");
  CHECK(undo.Count() == 1u);
  CHECK(undo.UndoLabel() == "Add letters");
  fail = true;
  CHECK_FALSE(undo.Undo());
  CHECK(text == "abc");
  CHECK_FALSE(undo.Execute(group()));
  CHECK(text == "abc");
  CHECK(undo.Count() == 1u);
  fail = false;
  REQUIRE(undo.Undo());
  CHECK(text.empty());
}

TEST_CASE("selection keeps order, a primary and a revision") {
  SelectionService selection;
  const EditId a{1}, b{2}, c{3};
  selection.Add(EditId::None);
  selection.Set(EditId::None);
  CHECK(selection.IsEmpty());
  CHECK(selection.Revision() == 0u);

  const std::vector<EditId> three{a, b, EditId::None, c, b};
  selection.Set(three);
  CHECK(std::vector(selection.Ids().begin(), selection.Ids().end()) == std::vector{a, c, b});
  const u64 revision = selection.Revision();
  selection.Add(b);
  selection.Set(three);
  selection.Remove(EditId{9});
  CHECK(selection.Revision() == revision);
  selection.Add(a);
  CHECK(selection.Primary() == a);
  selection.Toggle(a);
  CHECK_FALSE(selection.Contains(a));
  selection.Toggle(a);
  CHECK(selection.Primary() == a);
  CHECK(selection.Revision() > revision);
  selection.Clear();
  CHECK(selection.Primary() == EditId::None);
}

TEST_CASE("directory: ids survive recreation and are not reused") {
  ecs::World world;
  EntityDirectory directory;
  CHECK(directory.IdOf(ecs::InvalidEntity) == EditId::None);
  const ecs::Entity a = world.Create();
  const EditId id = directory.IdOf(a);
  CHECK(directory.IdOf(a) == id);
  directory.Unbind(id);
  CHECK_FALSE(directory.Resolve(id).IsValid());
  const ecs::Entity b = world.Create();
  directory.Bind(id, b);
  CHECK(directory.Resolve(id) == b);

  // Binding replaces what either side had.
  const EditId other = directory.IdOf(a);
  CHECK(other != id);
  directory.Bind(id, a);
  CHECK(directory.Resolve(id) == a);
  CHECK_FALSE(directory.Resolve(other).IsValid());
  CHECK(directory.IdOf(b) != id);

  directory.Clear();
  CHECK_FALSE(directory.Resolve(id).IsValid());
  CHECK(static_cast<u64>(directory.IdOf(a)) > static_cast<u64>(other));
}

TEST_CASE("directory: order and rebind follow the numbering of the world blob") {
  Editor editor;
  ecs::World &world = editor.World();
  std::vector<ecs::Entity> entities;
  for (int i = 0; i < 12; ++i) {
    entities.push_back(world.Create());
    world.Add<ecs::NameComponent>(entities.back()).Set("e" + std::to_string(i));
  }
  // Holes and reused slots, so that neither creation order nor the pool order is the index order.
  for (const int i : {7, 2, 9, 4}) {
    world.Destroy(entities[static_cast<size_t>(i)]);
  }
  for (int i = 12; i < 15; ++i) {
    world.Add<ecs::NameComponent>(world.Create()).Set("e" + std::to_string(i));
  }

  for (const int i : {0, 1, 3}) {
    mosaic::world::SetParent(world, entities[static_cast<size_t>(i)], entities[11]);
  }
  const auto children = [&](ecs::Entity parent) {
    std::vector<std::string> out;
    ecs::Entity child = world.Get<ecs::HierarchyComponent>(parent).first_child;
    for (; child.IsValid(); child = world.Get<ecs::HierarchyComponent>(child).next_sibling) {
      out.push_back(editor.Name(child));
    }
    return out;
  };
  const EditId parent = editor.directory.IdOf(entities[11]);
  const std::vector<std::string> siblings = children(entities[11]);

  const std::vector<EditId> order = editor.directory.Order(world);
  std::vector<std::string> names;
  for (const EditId id : order) {
    names.push_back(editor.Name(editor.At(id)));
  }
  std::vector<u8> blob;
  serialize::SaveWorldToBlob(world, editor.types, blob);

  // A fresh world: the loader of this SDK numbers entities in creation order, which in a world
  // with freed slots is not the index order.
  world = ecs::World{};
  REQUIRE(serialize::LoadWorldFromBlob(world, editor.types, blob));
  REQUIRE(editor.directory.Rebind(world, order));
  for (size_t i = 0u; i < order.size(); ++i) {
    CHECK(editor.Name(editor.At(order[i])) == names[i]);
  }
  CHECK(children(editor.At(parent)) == siblings);
  std::vector<u8> reloaded;
  serialize::SaveWorldToBlob(world, editor.types, reloaded);
  CHECK(reloaded == blob);

  const EditId extra = editor.directory.IdOf(world.Create());
  CHECK_FALSE(editor.directory.Rebind(world, order));
  CHECK(editor.directory.Resolve(extra).IsValid());
  std::vector<EditId> longer = order;
  longer.push_back(extra);
  longer.erase(longer.begin());
  longer.push_back(EditId{1000});
  REQUIRE(editor.directory.Rebind(world, longer));
  CHECK_FALSE(editor.directory.Resolve(order.front()).IsValid());
}

TEST_CASE("key chords format and parse") {
  const KeyChord chord{.key = input::Keys::S, .ctrl = true, .shift = true};
  CHECK(FormatKeyChord(chord) == "Ctrl+Shift+S");
  CHECK(ParseKeyChord("shift+CTRL+s").value() == chord);
  CHECK(ParseKeyChord("delete").value() == KeyChord{.key = input::Keys::Delete});
  CHECK(ParseKeyChord("Alt+-").value() == KeyChord{.key = input::Keys::Minus, .alt = true});
  for (const char *bad : {"", "Ctrl", "Ctrl+", "Ctrl+Ctrl+S", "Meta+S", "S+Ctrl", "Ctrl+Foo"}) {
    CAPTURE(bad);
    const auto parsed = ParseKeyChord(bad);
    REQUIRE_FALSE(parsed);
    CHECK(parsed.error().category == ErrorCategory::ParseFailure);
  }
}

TEST_CASE("a text field keeps the chords it acts on") {
  for (const char *own : {"S", "Shift+S", "Delete", "Ctrl+Z", "Ctrl+Shift+Z", "Ctrl+Left"}) {
    CAPTURE(own);
    CHECK(IsTextEditingChord(ParseKeyChord(own).value()));
  }
  for (const char *other : {"Ctrl+S", "Ctrl+K", "Alt+1", "Ctrl+Alt+C"}) {
    CAPTURE(other);
    CHECK_FALSE(IsTextEditingChord(ParseKeyChord(other).value()));
  }
}

TEST_CASE("command registry: validation, keymap and running") {
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app);
  CommandRegistry commands;
  int runs = 0;
  bool enabled = true;
  const auto command = [&](const char *id, std::optional<KeyChord> shortcut = std::nullopt) {
    return CommandDesc{.id = id, .shortcut = shortcut, .run = [&](App &) -> VoidResult {
                         ++runs;
                         return {};
                       }};
  };
  const KeyChord ctrl_a{.key = input::Keys::A, .ctrl = true};
  const KeyChord ctrl_b{.key = input::Keys::B, .ctrl = true};
  const KeyChord ctrl_c{.key = input::Keys::C, .ctrl = true};

  REQUIRE(commands.Add(command("a", ctrl_a)));
  CHECK_FALSE(commands.Add(command("a")));
  CHECK_FALSE(commands.Add(command("")));
  CHECK_FALSE(commands.Add(CommandDesc{.id = "norun"}));
  CHECK_FALSE(commands.Add(command("b", ctrl_a)));
  REQUIRE(commands.Add(command("b", ctrl_b)));

  // Errors change nothing.
  CHECK_FALSE(commands.ApplyKeymap("[]"));
  CHECK_FALSE(commands.ApplyKeymap("{"));
  CHECK_FALSE(commands.ApplyKeymap(R"({"a": "Ctrl+Q", "b": 4})"));
  CHECK_FALSE(commands.ApplyKeymap(R"({"a": "Ctrl+Q", "b": "Nope"})"));
  CHECK_FALSE(commands.ApplyKeymap(R"({"a": "Ctrl+B"})"));
  CHECK_FALSE(commands.ApplyKeymap(R"({"x": "Ctrl+Q", "y": "Ctrl+Q"})"));
  CHECK(commands.Find("a")->shortcut == ctrl_a);

  // A swap is fine, and ids without a command are kept.
  REQUIRE(commands.ApplyKeymap(R"({"a": "Ctrl+B", "b": "Ctrl+A", "later": "Ctrl+C"})"));
  CHECK(commands.FindByShortcut(ctrl_a)->id == "b");
  CHECK(commands.FindByShortcut(ctrl_b)->id == "a");
  REQUIRE(commands.Add(command("later")));
  CHECK(commands.Find("later")->shortcut == ctrl_c);
  // A default that the keymap has given away is dropped instead of refused.
  REQUIRE(commands.Add(command("d", ctrl_c)));
  CHECK_FALSE(commands.Find("d")->shortcut);
  REQUIRE(commands.ApplyKeymap(R"({"a": null})"));
  CHECK_FALSE(commands.Find("a")->shortcut);
  CHECK(commands.All().front().id == "a");

  REQUIRE(commands.Run(*app, "a"));
  CHECK(runs == 1);
  CHECK_FALSE(commands.Run(*app, "missing"));
  CHECK_FALSE(commands.IsEnabled(*app, "missing"));
  auto guarded = command("guarded");
  guarded.enabled = [&](App &) { return enabled; };
  REQUIRE(commands.Add(std::move(guarded)));
  enabled = false;
  const auto refused = commands.Run(*app, "guarded");
  REQUIRE_FALSE(refused);
  CHECK(refused.error().category == ErrorCategory::InvalidArgument);
  CHECK(runs == 1);
  CHECK(commands.Remove("guarded"));
  CHECK_FALSE(commands.Remove("guarded"));
}

TEST_CASE("command registry: the user's shortcuts go over the shipped ones and back") {
  CommandRegistry commands;
  const auto add = [&](const char *id, std::optional<KeyChord> shortcut = std::nullopt) {
    REQUIRE(commands.Add(
        {.id = id, .shortcut = shortcut, .run = [](App &) -> VoidResult { return {}; }}));
  };
  const auto keys = [&](const char *id) {
    const auto &shortcut = commands.Find(id)->shortcut;
    return shortcut ? FormatKeyChord(*shortcut) : std::string();
  };
  const KeyChord ctrl_a{.key = input::Keys::A, .ctrl = true};
  const KeyChord ctrl_q{.key = input::Keys::Q, .ctrl = true};
  add("a", ctrl_a);
  add("b", KeyChord{.key = input::Keys::B, .ctrl = true});
  REQUIRE(commands.ApplyKeymap(R"({"b": "Ctrl+K"})", KeymapLayer::Shipped));
  CHECK(commands.UserKeymap() == "{}\n");

  // The one that had the keys loses them.
  commands.SetShortcut("b", ctrl_a);
  CHECK(keys("b") == "Ctrl+A");
  CHECK(keys("a").empty());
  commands.SetShortcut("unknown", ctrl_q);
  CHECK(commands.FindByShortcut(ctrl_q) == nullptr);

  // What is written gives the same in another run, also for commands that are added later.
  const std::string saved = commands.UserKeymap();
  CommandRegistry next;
  REQUIRE(next.ApplyKeymap(R"({"b": "Ctrl+K"})", KeymapLayer::Shipped));
  REQUIRE(next.ApplyKeymap(saved));
  for (const CommandDesc &command : commands.All()) {
    CommandDesc copy{.id = command.id, .run = command.run};
    copy.shortcut = command.id == "a" ? std::optional(ctrl_a) : std::nullopt;
    REQUIRE(next.Add(std::move(copy)));
    CHECK(next.Find(command.id)->shortcut == command.shortcut);
    CHECK(next.Find(command.id)->default_shortcut == command.default_shortcut);
  }

  // The default again is no choice any more.
  commands.SetShortcut("b", commands.Find("b")->default_shortcut);
  CHECK(keys("b") == "Ctrl+K");
  commands.SetShortcut("a", ctrl_a);
  CHECK(commands.UserKeymap() == "{}\n");

  commands.SetShortcut("a", ctrl_q);
  commands.SetShortcut("b", ctrl_a);
  commands.ResetShortcuts();
  CHECK(keys("a") == "Ctrl+A");
  CHECK(keys("b") == "Ctrl+K");
}

TEST_CASE("command registry: a disabled command says what it needs") {
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app);
  CommandRegistry commands;
  bool ready = false;
  const auto run = [](App &) -> VoidResult { return {}; };
  REQUIRE(commands.Add({.id = "guarded",
                        .enabled = [&](App &) { return ready; },
                        .needs = "Open a project first.",
                        .run = run}));
  CHECK(commands.WhyDisabled(*app, "guarded") == "Open a project first.");
  CHECK(commands.Run(*app, "guarded").error().message.contains("Open a project first."));
  ready = true;
  CHECK(commands.WhyDisabled(*app, "guarded").empty());
  ready = false;
  const std::array focused{
      FocusedCommand{.id = "guarded", .enabled = [](App &) { return false; }, .run = run}};
  commands.SetFocused(&focused, focused);
  CHECK(commands.WhyDisabled(*app, "guarded") != "Open a project first.");
}

TEST_CASE("command registry: a command may change the registry while it runs") {
  auto app = App::Create({.install_crash_handler = false, .log_to_console = false});
  REQUIRE(app);
  CommandRegistry commands;
  const std::string long_text(200u, 'x'); // forces the capture onto the heap
  std::string seen;
  REQUIRE(commands.Add({.id = "self", .run = [&commands, &seen, long_text](App &) -> VoidResult {
                          commands.Remove("self");
                          for (int i = 0; i < 32; ++i) {
                            MOSAIC_TRY(
                                commands.Add({.id = "new" + std::to_string(i),
                                              .run = [](App &) -> VoidResult { return {}; }}));
                          }
                          seen = long_text;
                          return std::unexpected(Error{ErrorCategory::IoFailure, "own error"});
                        }}));
  const auto result = commands.Run(*app, "self");
  REQUIRE_FALSE(result);
  CHECK(result.error().category == ErrorCategory::IoFailure);
  CHECK(seen == long_text);
  CHECK(commands.All().size() == 32u);
}

TEST_CASE("fuzzy matching needs the characters in order, in any case") {
  CHECK(FuzzyScore("", "anything") == 0);
  CHECK(FuzzyScore("save", "Save Scene").has_value());
  CHECK(FuzzyScore("SVSC", "save scene").has_value());
  CHECK_FALSE(FuzzyScore("cs", "scene").has_value());
  CHECK_FALSE(FuzzyScore("scenes", "scene").has_value());
  CHECK_FALSE(FuzzyScore("a", "").has_value());
  // Other bytes compare exactly: the two letters differ in their second byte.
  CHECK(FuzzyScore("\xc3\xa9", "caf\xc3\xa9").has_value());
  CHECK_FALSE(FuzzyScore("\xc3\x89", "caf\xc3\xa9").has_value());
}

TEST_CASE("fuzzy matching prefers runs, word starts and early matches") {
  const auto score = [](std::string_view query, std::string_view text) {
    const auto found = FuzzyScore(query, text);
    REQUIRE(found.has_value());
    return *found;
  };
  CHECK(score("sce", "scene") > score("sce", "s c e"));
  CHECK(score("abc", "xabc") > score("abc", "xaxbxc"));
  CHECK(score("ss", "Save Scene") > score("ss", "Passes"));
  CHECK(score("sn", "sceneNew") > score("sn", "scenenew"));
  CHECK(score("s", "scene") > score("s", "abcdscene"));
  CHECK(score("new", "New Scene") > score("new", "Renew"));
  // The best placement counts, not the first: the "sc" run of Scene, not the S of Save.
  CHECK(score("sc", "Save Scene") == score("sc", "Xave Scene"));
  const std::string longer(100u, 'a');
  CHECK(FuzzyScore(longer, longer).has_value());
  CHECK_FALSE(FuzzyScore(longer + "b", longer).has_value());
}

TEST_CASE("ranking puts the best first and keeps the order of equals") {
  const std::vector<std::string_view> texts = {"Redo", "Undo", "Reset Layout", "Read", "Render"};
  std::vector<u32> order;
  RankByQuery("", texts, order);
  CHECK(order == std::vector<u32>{0u, 1u, 2u, 3u, 4u});
  RankByQuery("re", texts, order);
  CHECK(order == std::vector<u32>{0u, 2u, 3u, 4u});
  RankByQuery("do", texts, order);
  CHECK(order == std::vector<u32>{0u, 1u});
  RankByQuery("rl", texts, order);
  CHECK(order == std::vector<u32>{2u});
  const std::vector<std::string_view> paths = {"textures/sand.png", "textures/water.png"};
  RankByQuery("textures water", paths, order);
  CHECK(order == std::vector<u32>{1u});
  RankByQuery("zq", texts, order);
  CHECK(order.empty());
}

TEST_CASE("log store: ring cap, counts, snapshot and clear") {
  LogStore store;
  store.Write(logging::Priority::Info, "hello\n");
  store.Write(logging::Priority::Warning, "careful\r\n");
  store.Write(logging::Priority::Error, "boom");
  store.Write(logging::Priority::Fatal, "fatal");
  CHECK(store.WarnCount() == 1u);
  CHECK(store.ErrorCount() == 2u);
  const u64 rev = store.Revision();
  CHECK(rev == 4u);
  std::vector<LogEntry> entries;
  store.Snapshot(entries);
  REQUIRE(entries.size() == 4u);
  CHECK(entries[0].text == "hello");
  CHECK(entries[1].text == "careful");
  CHECK(entries[2].text == "boom");

  for (size_t i = 0u; i < LogStore::kCapacity; ++i) {
    store.Write(logging::Priority::Info, "line");
  }
  store.Snapshot(entries);
  CHECK(entries.size() == LogStore::kCapacity);
  CHECK(store.WarnCount() == 0u);
  CHECK(store.ErrorCount() == 0u);

  store.Write(logging::Priority::Warning, "again");
  CHECK(store.WarnCount() == 1u);

  store.Clear();
  store.Snapshot(entries);
  CHECK(entries.empty());
  CHECK(store.WarnCount() == 0u);
  CHECK(store.ErrorCount() == 0u);
  CHECK(store.Revision() > rev);
}
