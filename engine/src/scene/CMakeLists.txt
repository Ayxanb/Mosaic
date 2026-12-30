mosaic_add_module(
  NAME scene
  SOURCES
    scene.cpp
    prefab.cpp
    document_links.cpp
    scene_loader.cpp
  PUBLIC_DEPS mosaic::ecs mosaic::serialize
  PRIVATE_DEPS $<BUILD_INTERFACE:mosaic_json_internal>
)
