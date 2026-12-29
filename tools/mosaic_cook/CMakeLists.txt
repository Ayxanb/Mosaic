# Cooking logic as a library so that the tests can call it directly.
add_library(mosaic_cook_core STATIC
  cook_args.cpp
  depfile.cpp
  file_io.cpp
  ktx2_writer.cpp
  mesh_cook.cpp
  spirv_reflect.cpp
)
target_include_directories(mosaic_cook_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(mosaic_cook_core
  PUBLIC mosaic::assets
  PRIVATE mosaic_json_internal vendor::bc_compress $<BUILD_INTERFACE:vendor::stb>
)
if(MOSAIC_ENABLE_IMPORTERS)
  target_compile_definitions(mosaic_cook_core PRIVATE MOSAIC_COOK_HAS_IMPORTERS=1)
endif()

add_executable(mosaic_cook main.cpp)
# Makes UTF-8 the code page of arguments and paths. MSVC merges the manifest into its own.
if(MSVC)
  target_sources(mosaic_cook PRIVATE utf8.manifest)
elseif(WIN32)
  target_sources(mosaic_cook PRIVATE utf8.rc)
endif()
set_target_properties(mosaic_cook PROPERTIES OUTPUT_NAME "mosaic-cook")
target_link_libraries(mosaic_cook PRIVATE
  mosaic_cook_core
  mosaic_json_internal
  mosaic::platform
)

foreach(_cook_target IN ITEMS mosaic_cook_core mosaic_cook)
  set_target_properties(${_cook_target} PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
  )
  target_compile_features(${_cook_target} PRIVATE cxx_std_23)
  mosaic_apply_common_target(${_cook_target})
  mosaic_apply_config_opt(${_cook_target})
endforeach()

if(TARGET mosaic_tools)
  add_dependencies(mosaic_tools mosaic_cook)
endif()

set_target_properties(mosaic_cook PROPERTIES EXPORT_NAME cook)
install(TARGETS mosaic_cook EXPORT MosaicTargets RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
