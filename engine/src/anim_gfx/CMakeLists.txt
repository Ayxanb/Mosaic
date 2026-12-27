# Optional GPU skinning bridge (sole target linking animation + gfx).
set(_mosaic_anim_gfx_public_deps mosaic::gfx_3d)
if(TARGET mosaic::animation)
  list(APPEND _mosaic_anim_gfx_public_deps mosaic::animation)
endif()
mosaic_add_module(
  NAME anim_gfx
  SOURCES
    gpu_skinning_runtime.cpp
  PUBLIC_HEADERS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/anim_gfx/gpu_skinning_runtime.hpp"
  PUBLIC_DEPS ${_mosaic_anim_gfx_public_deps}
)
