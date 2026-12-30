# 2D sprite, tilemap, particle, and UI layout/submission runtime.
mosaic_add_module(
  NAME gfx_2d
  SOURCES
    renderer_2d.cpp
    renderer_2d_pass.cpp
    scene_2d_assets.cpp
  PUBLIC_HEADERS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/gfx_2d/components.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/gfx_2d/renderer_2d.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/gfx_2d/renderer_2d_pass.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/gfx_2d/scene_2d_assets.hpp"
  PUBLIC_DEPS
    mosaic::gfx
    mosaic::ecs
    mosaic::ui
)
