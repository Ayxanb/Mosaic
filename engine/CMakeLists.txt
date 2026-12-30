include(deps/HeaderOnly)

# Build-only JSON internals (bounded parser, JsonValue storage bridge) shared by
# engine sources and tools. Never installed or exported: consumers link it as
# PRIVATE $<BUILD_INTERFACE:mosaic_json_internal>.
add_library(mosaic_json_internal INTERFACE)
target_include_directories(mosaic_json_internal INTERFACE "${MOSAIC_ENGINE_ROOT}/src/internal")
target_link_libraries(mosaic_json_internal INTERFACE mosaic_build_config vendor::nlohmann)
# Here and not in mosaic_build_config: a game may use a copy of nlohmann of its own.
target_compile_definitions(mosaic_json_internal INTERFACE
  JSON_NOEXCEPTION=1
  JSON_HAS_FILESYSTEM=0
  JSON_HAS_EXPERIMENTAL_FILESYSTEM=0
)

# engine/modules.json is the list. Each module includes the third-party code it needs itself.
foreach(_module IN LISTS MOSAIC_MODULES)
  if(MOSAIC_MODULE_${_module}_ENABLED)
    add_subdirectory(src/${_module})
  endif()
endforeach()
