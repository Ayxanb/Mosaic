# Core graphics frame graph, render context, shader tooling, and HUD renderer.
set(_gfx_sources
  font_atlas.cpp
  frame_capture.cpp
  frame_graph.cpp
  frame_graph_sink.cpp
  hud_renderer.cpp
  render_context.cpp
  shader_hot_reload.cpp
  shader_pipeline.cpp
  staging_uploader.cpp
  text_layout.cpp
  texture_utils.cpp
)

set(_gfx_private_deps "")
if(TARGET vendor::stb)
  list(APPEND _gfx_private_deps $<BUILD_INTERFACE:vendor::stb>)
endif()

mosaic_add_module(
  NAME gfx
  SOURCES ${_gfx_sources}
  PUBLIC_DEPS mosaic::math mosaic::core mosaic::assets mosaic::rhi
  PRIVATE_DEPS ${_gfx_private_deps}
)

if(MOSAIC_ENABLE_FILE_WATCHER)
  target_compile_definitions(mosaic_gfx PRIVATE MOSAIC_HAS_FILE_WATCHER=1)
endif()
