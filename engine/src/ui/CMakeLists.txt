# Headless-safe UI layout, styling, focus, and retained widget module (Rank 4).
mosaic_add_module(
  NAME ui
  SOURCES
    layout.cpp
    style_sheet.cpp
  PUBLIC_HEADERS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/ui/components.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/ui/layout.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/ui/style_sheet.hpp"
  PUBLIC_DEPS
    mosaic::ecs
    mosaic::math
    mosaic::platform
  PRIVATE_DEPS
    $<BUILD_INTERFACE:mosaic_json_internal>
)
