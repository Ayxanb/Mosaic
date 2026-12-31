mosaic_add_module(
  NAME ecs
  SOURCES
    ecs.cpp
    ecs_runtime.cpp
    profiling.cpp
    system_scheduler.cpp
    transforms.cpp
    world_hierarchy.cpp
  PUBLIC_DEPS mosaic::core mosaic::app
  PRIVATE_DEPS $<BUILD_INTERFACE:mosaic_json_internal>
)
