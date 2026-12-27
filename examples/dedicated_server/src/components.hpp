#pragma once

/* What the server shares with its rules module. */

#include <mosaic/base/reflect.hpp>
#include <mosaic/math/math.hpp>

namespace server {

struct Velocity {
  glm::vec3 value{0.0f};
};

} /* namespace server */

REFLECT_BEGIN(server::Velocity)
REFLECT_FIELD(value)
REFLECT_END()
