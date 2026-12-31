editor_add_library(shader_tools
  SOURCES shader_build.cpp
  HEADERS shader_build.hpp
  PUBLIC_DEPS mosaic::assets mosaic::rhi
  PRIVATE_DEPS mosaic::gfx mosaic::platform
)
