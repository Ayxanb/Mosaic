#pragma once

/* A registry with one component that has every kind of field a document can hold, and a relation.
 */

#include <string>
#include <vector>

#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/entity.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/serialize/component_metadata.hpp>

enum class FuzzStance : u8 { Idle, Guard, Flee };
MOSAIC_REFLECT_ENUM(FuzzStance, Idle, Guard, Flee)

struct FuzzUnitComponent {
  std::string label;
  std::vector<u32> counts;
  std::vector<std::string> tags;
  mosaic::ecs::Entity target;
  FuzzStance stance = FuzzStance::Idle;
  bool alive = true;
  i32 level = 0;
  f32 health = 1.0f;
  glm::vec3 home{0.0f};
  glm::quat facing{1.0f, 0.0f, 0.0f, 0.0f};
};

MOSAIC_REFLECT_BEGIN(FuzzUnitComponent)
MOSAIC_REFLECT_FIELD(label)
MOSAIC_REFLECT_FIELD(counts)
MOSAIC_REFLECT_FIELD(tags)
MOSAIC_REFLECT_FIELD(target)
MOSAIC_REFLECT_FIELD(stance)
MOSAIC_REFLECT_FIELD(alive)
MOSAIC_REFLECT_FIELD(level)
MOSAIC_REFLECT_FIELD(health)
MOSAIC_REFLECT_FIELD(home)
MOSAIC_REFLECT_FIELD(facing)
MOSAIC_REFLECT_END()

struct FuzzFollows {};

namespace mosaic::fuzz {

inline const serialize::TypeRegistry &UnitRegistry() {
  static const serialize::TypeRegistry kRegistry = [] {
    serialize::TypeRegistry registry;
    (void)registry.Register<FuzzUnitComponent>("fuzz.unit", "Fuzz Unit", "Fuzz");
    (void)registry.RegisterRelation<FuzzFollows>("fuzz.follows");
    return registry;
  }();
  return kRegistry;
}

} /* namespace mosaic::fuzz */
