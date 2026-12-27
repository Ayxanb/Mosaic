mosaic_add_module(
  NAME serialize
  SOURCES
    component_metadata.cpp
    hot_reload_binding.cpp
    type_registry.cpp
    world_serializer.cpp
  PUBLIC_DEPS mosaic::ecs
  PRIVATE_DEPS mosaic::modules mosaic::platform $<BUILD_INTERFACE:mosaic_json_internal>
)
