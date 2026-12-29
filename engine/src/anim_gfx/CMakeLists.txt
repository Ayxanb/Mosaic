# Optional GPU skinning bridge (sole target linking animation + gfx).
mosaic_add_module(
  NAME anim_gfx
  SOURCES
    gpu_skinning_runtime.cpp
  PUBLIC_HEADERS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/anim_gfx/gpu_skinning_runtime.hpp"
  PUBLIC_DEPS mosaic::gfx_3d mosaic::animation
)
