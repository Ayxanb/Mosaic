include(deps/Jolt)

set(MOSAIC_PHYSICS_PRIV_DEPS mosaic::serialize)
if(MOSAIC_SHARED_LIBS)
  list(APPEND MOSAIC_PHYSICS_PRIV_DEPS $<BUILD_INTERFACE:vendor::jolt>)
else()
  list(APPEND MOSAIC_PHYSICS_PRIV_DEPS vendor::jolt)
endif()

mosaic_add_module(
  NAME physics
  SOURCES
    interpolation.cpp
    jolt_job_adapter.cpp
    physics_shapes.cpp
    physics_system.cpp
    module.cpp
    scene.cpp
  PUBLIC_DEPS mosaic::ecs mosaic::assets
  PRIVATE_DEPS ${MOSAIC_PHYSICS_PRIV_DEPS}
)
