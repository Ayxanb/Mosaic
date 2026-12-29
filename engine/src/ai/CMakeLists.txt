include(deps/Recast)

set(MOSAIC_AI_PRIV_DEPS mosaic::serialize)
if(MOSAIC_SHARED_LIBS)
  list(APPEND MOSAIC_AI_PRIV_DEPS $<BUILD_INTERFACE:vendor::recast>)
else()
  list(APPEND MOSAIC_AI_PRIV_DEPS vendor::recast)
endif()

mosaic_add_module(
  NAME ai
  SOURCES
    behavior_tree.cpp
    behavior_tree_system.cpp
    crowd_agent.cpp
    local_avoidance.cpp
    navigation_system.cpp
    module.cpp
    tiled_navmesh.cpp
  PUBLIC_DEPS mosaic::ecs mosaic::spatial
  PRIVATE_DEPS ${MOSAIC_AI_PRIV_DEPS}
)
