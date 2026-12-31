add_executable(mosaic_tps_sample
  src/main.cpp
  src/tps_courtyard.cpp
  src/tps_character.cpp
  src/tps_render.cpp
)
mosaic_apply_common_target(mosaic_tps_sample)
mosaic_apply_config_opt(mosaic_tps_sample)

target_link_libraries(mosaic_tps_sample PRIVATE
  mosaic::app
  mosaic::ai
  mosaic::assets
  mosaic::ecs
  mosaic::platform
  mosaic::input
  mosaic::rhi
  mosaic::gfx_3d
  mosaic::physics
  mosaic::audio
  mosaic::animation
  mosaic::anim_physics
  mosaic::modules
  mosaic::stats
  mosaic::math
  mosaic::core
)

if(TARGET mosaic::anim_gfx)
  target_link_libraries(mosaic_tps_sample PRIVATE mosaic::anim_gfx)
  target_compile_definitions(mosaic_tps_sample PRIVATE MOSAIC_HAS_ANIM_GFX=1)
endif()

if(TARGET mosaic_slang_shaders)
  add_dependencies(mosaic_tps_sample mosaic_slang_shaders)
endif()

# The sample prefers .fbx over .glb, so a file removed from the sources must not linger in the copy.
add_custom_command(TARGET mosaic_tps_sample POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${PROJECT_BINARY_DIR}/bin/content/tps_sample/mixamo"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/assets"
    "${PROJECT_BINARY_DIR}/bin/content/tps_sample"
  COMMENT "Syncing TPS sample assets"
  VERBATIM
)

configure_file("pack.json" "${PROJECT_BINARY_DIR}/bin/content/tps_sample/pack.json" COPYONLY)
