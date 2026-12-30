#pragma once

#include <mosaic/ecs/world.hpp>
#include <mosaic/scene/scene.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "document_links.hpp"

namespace mosaic::scene {

struct SceneContents {
  SceneLoadResult scene{};
  DocumentLinks links{}; /* not applied yet */
};

/* Creates the entities of a scene document in `world` and finds what links them. Uses nothing else
   that is not const, so another thread can fill a world of its own. On an error the entities
   created so far are destroyed. */
[[nodiscard]] Result<SceneContents> ReadSceneContents(ecs::World &world,
                                                      const nlohmann::json &scene_json,
                                                      const TypeRegistry &registry);

} /* namespace mosaic::scene */
