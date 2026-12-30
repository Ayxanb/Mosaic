mosaic_add_module(
  NAME ecs
  SOURCES
    ecs.cpp
    ecs_runtime.cpp
    profiling.cpp
    system_scheduler.cpp
    transforms.cpp
    world_hierarchy.cpp
    world_origin.cpp
  PUBLIC_DEPS mosaic::core mosaic::app
)
