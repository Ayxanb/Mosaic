# A backend is a directory here with a backend.cmake. It adds to MOSAIC_RHI_SRCS,
# MOSAIC_RHI_PRIV_DEPS and MOSAIC_RHI_DEFS. If users of a static SDK must find a package to link it,
# it also sets MOSAIC_RHI_SDK_PACKAGE and MOSAIC_RHI_SDK_TARGET.
set(MOSAIC_RHI_SRCS
  format_info.cpp
  renderdoc_hook.cpp
  rhi_device.cpp
  rhi_encoder.cpp
)
set(MOSAIC_RHI_PRIV_DEPS "")
set(MOSAIC_RHI_DEFS "")
set(MOSAIC_RHI_SDK_PACKAGE "")
set(MOSAIC_RHI_SDK_TARGET "")
include("${CMAKE_CURRENT_SOURCE_DIR}/${MOSAIC_RHI_BACKEND}/backend.cmake")
set_property(GLOBAL PROPERTY MOSAIC_RHI_SDK_PACKAGE "${MOSAIC_RHI_SDK_PACKAGE}")
set_property(GLOBAL PROPERTY MOSAIC_RHI_SDK_TARGET "${MOSAIC_RHI_SDK_TARGET}")

mosaic_add_module(
  NAME rhi
  SOURCES ${MOSAIC_RHI_SRCS}
  PUBLIC_DEPS mosaic::platform
  PRIVATE_DEPS ${MOSAIC_RHI_PRIV_DEPS}
  COMPILE_DEFS ${MOSAIC_RHI_DEFS}
  INTERNAL_SRC_ACCESS
)
