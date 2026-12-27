editor_add_library(rhi_imgui
  SOURCES imgui_platform.cpp imgui_renderer.cpp
  HEADERS imgui_platform.hpp imgui_renderer.hpp
  PUBLIC_DEPS mosaic::platform mosaic::rhi mosaic::gfx editor_vendor::imgui
  PRIVATE_DEPS mosaic::assets)
