add_executable(mosaic_hello_3d src/main.cpp)
mosaic_apply_common_target(mosaic_hello_3d)
mosaic_apply_config_opt(mosaic_hello_3d)

target_link_libraries(mosaic_hello_3d PRIVATE
  mosaic::app
  mosaic::assets
  mosaic::ecs
  mosaic::platform
  mosaic::rhi
  mosaic::gfx_3d
  mosaic::math
  mosaic::core
)

# Debug builds recompile and reload the engine shaders the sample uses while it runs.
if(MOSAIC_ENABLE_FILE_WATCHER AND TARGET mosaic_cook AND CMAKE_BUILD_TYPE STREQUAL "Debug")
  mosaic_find_slangc(_slangc)
  target_compile_definitions(mosaic_hello_3d PRIVATE
    HELLO_3D_SHADER_HOT_RELOAD
    "HELLO_3D_SHADER_SOURCES=\"${MOSAIC_ENGINE_ROOT}/assets/shaders_slang\""
    "HELLO_3D_COOK=\"$<TARGET_FILE:mosaic_cook>\""
    "HELLO_3D_SLANGC=\"${_slangc}\"")
endif()

if(TARGET mosaic_slang_shaders)
  add_dependencies(mosaic_hello_3d mosaic_slang_shaders)
endif()

configure_file("pack.json" "${PROJECT_BINARY_DIR}/bin/content/hello_3d/pack.json" COPYONLY)
