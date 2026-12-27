editor_add_library(scene_view
  SOURCES scene_view.cpp
  HEADERS scene_view.hpp
  PUBLIC_DEPS mosaic::gfx_3d mosaic::gfx mosaic::rhi
  PRIVATE_DEPS mosaic::assets
)

editor_add_shader(scene_view_surface STAGES fragment)
editor_add_shader(scene_view_occlusion STAGES vertex fragment)
add_dependencies(editor_scene_view editor_shaders)
