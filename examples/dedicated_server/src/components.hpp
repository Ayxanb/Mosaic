#pragma once

/* What the server shares with its rules module. */

#include <mosaic/base/reflect.hpp>
#include <mosaic/math/math.hpp>

namespace server {

struct Velocity {
  glm::vec3 value{0.0f};
};

} /* namespace server */

MOSAIC_REFLECT_BEGIN(server::Velocity)
MOSAIC_REFLECT_FIELD(value)
MOSAIC_REFLECT_END()
