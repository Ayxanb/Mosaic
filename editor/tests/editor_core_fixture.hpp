#pragma once

#include <span>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/components.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/serialize/world_serializer.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/scene_document.hpp"

namespace test {

/// A component with every kind of entity reference the engine can express.
struct Link {
  mosaic::ecs::Entity target{};
  std::vector<mosaic::ecs::Entity> others{};
  std::string note{};
  i32 count = 0;
};

struct Owns {};

} // namespace test

MOSAIC_REFLECT_BEGIN(::test::Link)
MOSAIC_REFLECT_FIELD(target)
MOSAIC_REFLECT_FIELD(others)
MOSAIC_REFLECT_FIELD(note)
MOSAIC_REFLECT_FIELD(count)
MOSAIC_REFLECT_END()

namespace test {

using namespace mosaic;
using namespace mosaic::editor;

/// The services of editor.core without an App.
struct Editor {
  serialize::TypeRegistry types;
  EntityDirectory directory;
  SelectionService selection;
  UndoStack undo{100000u};
  SceneDocument document{types, directory, selection, undo};
  EditContext ctx{document, directory, selection, types};

  Editor() {
    REQUIRE(types.Register<ecs::LightComponent>("light", "Light", "Rendering"));
    REQUIRE(types.Register<ecs::RigidbodyComponent>("rigidbody", "Rigidbody", "Physics"));
    REQUIRE(types.Register<ecs::JointComponent>("joint", "Joint", "Physics"));
    REQUIRE(types.Register<Link>("test.link", "Link", "Test"));
    REQUIRE(types.RegisterRelation<Owns>("test.owns"));
  }

  ecs::World &World() { return document.World(); }
  ecs::Entity At(EditId id) { return directory.Resolve(id); }
  std::vector<u8> Blob() {
    std::vector<u8> blob;
    serialize::SaveWorldToBlob(World(), types, blob);
    return blob;
  }
  void Run(std::unique_ptr<EditCommand> command) {
    const auto done = undo.Execute(std::move(command));
    REQUIRE_MESSAGE(done.has_value(), done.error().message);
  }
  EditId Create(const char *name, EditId parent = EditId::None) {
    Run(MakeCreateEntity(ctx, {.name = name, .parent = parent}));
    return selection.Primary();
  }
  void Undo() {
    const auto done = undo.Undo();
    REQUIRE_MESSAGE(done.has_value(), done.error().message);
  }
  void Redo() {
    const auto done = undo.Redo();
    REQUIRE_MESSAGE(done.has_value(), done.error().message);
  }
  std::string Name(ecs::Entity entity) {
    return std::string(World().Get<ecs::NameComponent>(entity).Get());
  }
  /// Names of the children of `parent`, first to last.
  std::vector<std::string> Children(EditId parent) {
    std::vector<std::string> names;
    ecs::Entity child = World().Get<ecs::HierarchyComponent>(At(parent)).first_child;
    while (child.IsValid()) {
      names.push_back(Name(child));
      child = World().Get<ecs::HierarchyComponent>(child).next_sibling;
    }
    return names;
  }
};

} // namespace test
