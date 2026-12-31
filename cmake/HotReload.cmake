# Hot-reloadable modules and the executables that host them. There must be one
# copy of the engine's registries. In a SHARED build the engine libraries
# provide it and host and modules link them. In a STATIC build the modules
# compile against the engine headers only and take every engine symbol from the
# host, which therefore links the engine libraries whole and exports its symbols.

# mosaic_enable_hot_reload_host(<target> <engine library>...)
# The libraries are the static engine libraries whose symbols modules use.
function(mosaic_enable_hot_reload_host target)
  if(MOSAIC_SHARED_LIBS)
    return()
  endif()
  set_target_properties(${target} PROPERTIES ENABLE_EXPORTS ON)
  if(MINGW)
    target_link_options(${target} PRIVATE -Wl,--export-all-symbols)
  elseif(MSVC)
    set_target_properties(${target} PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
  endif()
  # Not $<LINK_LIBRARY:WHOLE_ARCHIVE>, which rejects libraries that others link plainly before
  # CMake 3.30.
  if(MSVC)
    list(TRANSFORM ARGN REPLACE "(.+)" "LINKER:/WHOLEARCHIVE:$<TARGET_FILE:\\1>" OUTPUT_VARIABLE _options)
  elseif(APPLE)
    list(TRANSFORM ARGN REPLACE "(.+)" "LINKER:-force_load,$<TARGET_FILE:\\1>" OUTPUT_VARIABLE _options)
  else()
    list(TRANSFORM ARGN REPLACE "(.+)" "$<TARGET_FILE:\\1>" OUTPUT_VARIABLE _options)
    list(PREPEND _options "LINKER:--whole-archive")
    list(APPEND _options "LINKER:--no-whole-archive")
  endif()
  target_link_options(${target} PRIVATE ${_options})
  target_link_libraries(${target} PRIVATE ${ARGN})
endfunction()

# mosaic_add_hot_reload_module(<name> <host> <source>)
# The module links mosaic::scene, directly or through the host.
function(mosaic_add_hot_reload_module name host source)
  add_library(${name} MODULE ${source})
  mosaic_apply_common_target(${name})
  mosaic_apply_config_opt(${name})
  if(MOSAIC_SHARED_LIBS)
    target_link_libraries(${name} PRIVATE mosaic::scene)
  else()
    # Usage requirements only: linking the static libraries would give the module
    # its own registries. SYSTEM because the property mixes in vendor headers.
    foreach(_module IN ITEMS mosaic_scene mosaic_ecs)
      target_include_directories(${name} SYSTEM PRIVATE
        "$<TARGET_PROPERTY:${_module},INTERFACE_INCLUDE_DIRECTORIES>")
      target_compile_definitions(${name} PRIVATE
        "$<TARGET_PROPERTY:${_module},INTERFACE_COMPILE_DEFINITIONS>")
    endforeach()
    target_link_libraries(${name} PRIVATE ${host})
  endif()
  # GNU unique symbols would pin a module in memory and share statics between builds.
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(${name} PRIVATE -fno-gnu-unique)
  endif()
endfunction()
