add_executable(mosaic_vulkan_sandbox src/main.cpp)
mosaic_apply_common_target(mosaic_vulkan_sandbox)
mosaic_apply_config_opt(mosaic_vulkan_sandbox)

target_link_libraries(mosaic_vulkan_sandbox PRIVATE
  mosaic::app
  mosaic::assets
  mosaic::ecs
  mosaic::platform
  mosaic::rhi
  mosaic::gfx
  mosaic::math
  mosaic::core
)

mosaic_add_slang_shader(
  NAME sandbox
  SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/sandbox.slang"
  OUTPUT_DIR "${PROJECT_BINARY_DIR}/bin/content/sandbox/shaders"
  STAGES vertex fragment
  OUT_FILES_VAR _sandbox_shaders
)
add_custom_target(mosaic_shader_sandbox DEPENDS ${_sandbox_shaders})
add_dependencies(mosaic_vulkan_sandbox mosaic_shader_sandbox)
configure_file("pack.json" "${PROJECT_BINARY_DIR}/bin/content/sandbox/pack.json" COPYONLY)
