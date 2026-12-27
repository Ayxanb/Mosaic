mosaic_add_module(
  NAME input
  SOURCES
    actions.cpp
    module.cpp
  PUBLIC_DEPS mosaic::core mosaic::modules
  PRIVATE_DEPS mosaic::app $<BUILD_INTERFACE:mosaic_json_internal>
)
