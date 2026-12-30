# Runs one project in a window of its own: the top of the stack, which nothing else links.
mosaic_add_module(
  NAME standalone
  SOURCES
    standalone.cpp
  PUBLIC_HEADERS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/standalone/standalone.hpp"
  PUBLIC_DEPS
    mosaic::modules
  PRIVATE_DEPS
    mosaic::app
    mosaic::assets
    mosaic::ecs
    mosaic::gfx
    mosaic::gfx_2d
    mosaic::gfx_3d
    mosaic::platform
    mosaic::rhi
    mosaic::scene
    mosaic::serialize
    mosaic::ui
)
