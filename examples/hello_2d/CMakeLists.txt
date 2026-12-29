add_executable(mosaic_hello_2d src/main.cpp)
mosaic_apply_common_target(mosaic_hello_2d)
mosaic_apply_config_opt(mosaic_hello_2d)

target_link_libraries(mosaic_hello_2d PRIVATE
  mosaic::app
  mosaic::assets
  mosaic::ecs
  mosaic::platform
  mosaic::rhi
  mosaic::gfx_2d
  mosaic::ui
  mosaic::math
  mosaic::core
)

if(TARGET mosaic_slang_shaders)
  add_dependencies(mosaic_hello_2d mosaic_slang_shaders)
endif()

foreach(_file IN ITEMS pack.json ui/style.json)
  configure_file("${_file}" "${PROJECT_BINARY_DIR}/bin/content/hello_2d/${_file}" COPYONLY)
endforeach()
