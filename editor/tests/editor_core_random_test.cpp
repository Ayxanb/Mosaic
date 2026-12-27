// A long run of random edits, undos and redos against the saved form of the world.
#include <chrono>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "editor_core_fixture.hpp"

namespace {

using namespace test;

PoseEdit Nudge(Editor &editor, EditId id) {
  const auto &transform = editor.World().Get<ecs::TransformComponent>(editor.At(id));
  PoseEdit edit{.id = id};
  edit.before = {transform.position, transform.rotation, transform.scale};
  edit.after = edit.before;
  edit.after.position.x += 0.5f;
  return edit;
}

JsonValue Read(Editor &editor, EditId id, const char *component) {
  return editor.types.Find(component)->write_json(editor.World(), editor.At(id)).value();
}

// What an inspector would record for an entity field: ids, never handles.
class SetLink final : public EditCommand {
public:
  SetLink(Editor &editor, EditId owner, EditId target)
      : editor_(editor), owner_(owner), target_(target) {}
  std::string_view Label() const noexcept override { return "Link"; }
  VoidResult Apply() override {
    Link &link = editor_.World().Get<Link>(editor_.At(owner_));
    previous_ = Ids(link);
    link.target = editor_.At(target_);
    link.others.push_back(editor_.At(target_));
    return {};
  }
  VoidResult Revert() override {
    Link &link = editor_.World().Get<Link>(editor_.At(owner_));
    link.target = editor_.At(previous_.front());
    link.others.clear();
    for (size_t i = 1u; i < previous_.size(); ++i) {
      link.others.push_back(editor_.At(previous_[i]));
    }
    return {};
  }

private:
  std::vector<EditId> Ids(const Link &link) {
    const auto id = [&](ecs::Entity e) {
      return editor_.World().IsValid(e) ? editor_.directory.IdOf(e) : EditId::None;
    };
    std::vector<EditId> ids{id(link.target)};
    for (const ecs::Entity other : link.others) {
      ids.push_back(id(other));
    }
    return ids;
  }

  Editor &editor_;
  EditId owner_;
  EditId target_;
  std::vector<EditId> previous_;
};

class AddOwns final : public EditCommand {
public:
  AddOwns(Editor &editor, EditId source, EditId target)
      : editor_(editor), source_(source), target_(target) {}
  std::string_view Label() const noexcept override { return "Own"; }
  VoidResult Apply() override {
    had_ = editor_.World().HasRelation<Owns>(editor_.At(source_), editor_.At(target_));
    editor_.World().AddRelation<Owns>(editor_.At(source_), editor_.At(target_));
    return {};
  }
  VoidResult Revert() override {
    if (!had_) {
      editor_.World().RemoveRelation<Owns>(editor_.At(source_), editor_.At(target_));
    }
    return {};
  }

private:
  Editor &editor_;
  EditId source_;
  EditId target_;
  bool had_ = false;
};

} // namespace

TEST_CASE("random edits, undos and redos return to the recorded worlds") {
  Editor editor;
  ecs::World &world = editor.World();
  std::mt19937 random(20260801u);
  const auto pick = [&](size_t count) { return static_cast<size_t>(random() % count); };
  const auto ids = [&] { return editor.directory.Order(world); };

  struct State {
    std::vector<u8> blob;
    std::vector<EditId> order;
  };
  std::vector<State> history{{editor.Blob(), ids()}};
  const char *const components[] = {"light",  "rigidbody", "joint",    "test.link",
                                    "folder", "name",      "transform"};
  int executed = 0, rejected = 0, undone = 0, redone = 0, merged = 0;
  const auto execute = [&](std::unique_ptr<EditCommand> command) {
    const size_t position = editor.undo.Position();
    if (!editor.undo.Execute(std::move(command))) {
      ++rejected;
      REQUIRE(editor.Blob() == history[position].blob);
      return false;
    }
    ++executed;
    merged += editor.undo.Position() == position ? 1 : 0;
    history.resize(editor.undo.Position() + 1u);
    history.back() = {editor.Blob(), ids()};
    return true;
  };
  const auto start = std::chrono::steady_clock::now();

  for (int step = 0; step < 2000; ++step) {
    CAPTURE(step);
    const size_t choice = pick(100u);
    if (choice < 10u) {
      // Back a few steps, then forward again part of the way.
      const auto check = [&] {
        const State &expected = history[editor.undo.Position()];
        REQUIRE(editor.Blob() == expected.blob);
        REQUIRE(ids() == expected.order);
      };
      size_t back = 0u;
      for (size_t n = 1u + pick(8u); n > 0u && editor.undo.CanUndo(); --n, ++back, ++undone) {
        editor.Undo();
        check();
      }
      for (size_t n = pick(back + 1u); n > 0u; --n, ++redone) {
        editor.Redo();
        check();
      }
      continue;
    }

    const std::vector<EditId> all = ids();
    const auto any = [&] { return all.empty() ? EditId::None : all[pick(all.size())]; };
    const EditId id = any();
    const ecs::Entity entity = editor.At(id);
    const std::string component = components[pick(std::size(components))];
    std::unique_ptr<EditCommand> command;
    bool drag = false;
    if (all.size() < 4u || choice < 36u) {
      NewEntity made{.name = "E" + std::to_string(step),
                     .parent = pick(3u) == 0u ? EditId::None : any()};
      if (pick(3u) == 0u)
        made.components.push_back(
            {.name = "light", .data = JsonValue::Parse(R"({"intensity": 3.0})").value()});
      command = MakeCreateEntity(editor.ctx, std::move(made));
    } else if (choice < 45u || (all.size() > 40u && choice < 60u)) {
      const std::vector<EditId> doomed{id, any()};
      command = MakeDeleteEntities(editor.ctx, doomed);
    } else if (choice < 50u && all.size() < 40u) {
      const std::vector<EditId> copied{id, any()};
      command = MakeDuplicateEntities(editor.ctx, copied);
    } else if (choice < 60u) {
      command = MakeReparent(editor.ctx, id, pick(4u) == 0u ? EditId::None : any(), pick(2u) == 0u);
    } else if (choice < 64u) {
      command = MakeRenameEntity(editor.ctx, id, "R" + std::to_string(pick(1000u)));
    } else if (choice < 72u && world.Has<ecs::TransformComponent>(entity)) {
      drag = pick(2u) == 0u;
      command = MakeSetPoses(editor.ctx, {Nudge(editor, id)});
    } else if (choice < 80u) {
      command = MakeAddComponent(editor.ctx, id, component);
    } else if (choice < 85u) {
      command = MakeRemoveComponent(editor.ctx, id, component);
    } else if (choice < 90u && world.Has<ecs::LightComponent>(entity)) {
      JsonValue after = Read(editor, id, "light");
      REQUIRE(after.Set("intensity", JsonValue(static_cast<f64>(pick(8u)))));
      command = MakeSetComponentJson(editor.ctx, "light", "intensity",
                                     {{id, Read(editor, id, "light"), std::move(after)}});
    } else if (choice < 97u && world.Has<Link>(entity)) {
      command = std::make_unique<SetLink>(editor, id, any());
    } else if (!all.empty() && choice < 99u) {
      command = std::make_unique<AddOwns>(editor, id, any());
    } else {
      editor.undo.Seal();
      continue;
    }

    if (execute(std::move(command)) && drag) {
      // A drag: further poses of the same entity fold into the step just made.
      for (size_t n = 1u + pick(3u); n > 0u; --n) {
        REQUIRE(execute(MakeSetPoses(editor.ctx, {Nudge(editor, id)})));
      }
      editor.undo.Seal();
    }
  }

  while (editor.undo.CanUndo()) {
    editor.Undo();
    REQUIRE(editor.Blob() == history[editor.undo.Position()].blob);
  }
  while (editor.undo.CanRedo()) {
    editor.Redo();
    REQUIRE(editor.Blob() == history[editor.undo.Position()].blob);
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start);
  CHECK(merged > 100);
  MESSAGE("executed " << executed << ", merged " << merged << ", rejected " << rejected
                      << ", undone " << undone << ", redone " << redone << ", entities "
                      << world.EntityCount() << ", " << elapsed.count() << " ms");
}
