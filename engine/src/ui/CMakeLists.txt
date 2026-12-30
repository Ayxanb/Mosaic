# Headless-safe UI layout, styling, focus, and retained widget module.
mosaic_add_module(
  NAME ui
  SOURCES
    app_view.cpp
    layout.cpp
    module.cpp
    style_sheet.cpp
  PUBLIC_HEADERS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/ui/components.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/ui/app_view.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/ui/layout.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/ui/module.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/ui/style_sheet.hpp"
  PUBLIC_DEPS
    mosaic::ecs
    mosaic::math
    mosaic::modules
    mosaic::platform
  PRIVATE_DEPS
    mosaic::app
    mosaic::serialize
    $<BUILD_INTERFACE:mosaic_json_internal>
)
