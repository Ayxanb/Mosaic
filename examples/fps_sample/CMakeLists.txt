add_executable(mosaic_fps_sample
  src/main.cpp
  src/fps_arena.cpp
  src/fps_gameplay.cpp
  src/fps_render.cpp
  src/fps_sentinels.cpp
)
mosaic_apply_common_target(mosaic_fps_sample)
mosaic_apply_config_opt(mosaic_fps_sample)

target_link_libraries(mosaic_fps_sample PRIVATE
  mosaic::app
  mosaic::ai
  mosaic::assets
  mosaic::ecs
  mosaic::scene
  mosaic::platform
  mosaic::input
  mosaic::rhi
  mosaic::gfx_3d
  mosaic::physics
  mosaic::audio
  mosaic::modules
  mosaic::stats
  mosaic::math
  mosaic::core
)

mosaic_add_slang_shader(
  NAME fps_sample
  SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/fps_sample.slang"
  OUTPUT_DIR "${PROJECT_BINARY_DIR}/bin/content/fps_sample/shaders"
  STAGES vertex fragment
  OUT_FILES_VAR _fps_sample_shaders
)
add_custom_target(mosaic_shader_fps_sample DEPENDS ${_fps_sample_shaders})
add_dependencies(mosaic_fps_sample mosaic_shader_fps_sample)
if(TARGET mosaic_slang_shaders)
  add_dependencies(mosaic_fps_sample mosaic_slang_shaders)
endif()

# Textures are cooked at build time by the same mosaic-cook as the shaders.
mosaic_find_cook(_fps_cook _fps_cook_depends)
if(NOT _fps_cook)
  message(FATAL_ERROR
    "mosaic_fps_sample: no runnable mosaic-cook. Configure with -DMOSAIC_BUILD_TOOLS=ON, or set "
    "MOSAIC_COOK_EXECUTABLE to a host mosaic-cook.")
endif()
set(_fps_texture_dir "${PROJECT_BINARY_DIR}/bin/content/fps_sample/textures")
set(_fps_crate_texture "${_fps_texture_dir}/crate_albedo.ktx2")
add_custom_command(
  OUTPUT "${_fps_crate_texture}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_fps_texture_dir}"
  COMMAND ${_fps_cook} cook-texture "${CMAKE_CURRENT_SOURCE_DIR}/textures/crate_albedo.png"
    "${_fps_crate_texture}" --bc7 --mipmaps --srgb
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/textures/crate_albedo.png" ${_fps_cook_depends}
  COMMENT "Cooking FPS sample textures"
  VERBATIM
)
add_custom_target(mosaic_textures_fps_sample DEPENDS "${_fps_crate_texture}")
add_dependencies(mosaic_fps_sample mosaic_textures_fps_sample)

configure_file("pack.json" "${PROJECT_BINARY_DIR}/bin/content/fps_sample/pack.json" COPYONLY)

add_custom_command(TARGET mosaic_fps_sample POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/assets"
    "${PROJECT_BINARY_DIR}/bin/content/fps_sample"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/mods"
    "${PROJECT_BINARY_DIR}/bin/content/mods"
  COMMENT "Syncing FPS sample assets and mods"
  VERBATIM
)
