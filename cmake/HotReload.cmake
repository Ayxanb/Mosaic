# Hot-reloadable modules and the executables that host them. There must be one
# copy of the engine's registries. In a SHARED build the engine libraries
# provide it and host and modules link them. In a STATIC build the modules
# compile against the engine headers only and take every engine symbol from the
# host, which therefore links the engine libraries whole and exports its symbols.

# CMake's own WHOLE_ARCHIVE passes --push-state, which lld rejects for MinGW
# targets. A link feature is read from the directory of the target, so this file
# is included there.
if(MINGW)
  set(CMAKE_LINK_LIBRARY_USING_MOSAIC_WHOLE_ARCHIVE
    "LINKER:--whole-archive" "<LINK_ITEM>" "LINKER:--no-whole-archive")
  set(CMAKE_LINK_LIBRARY_USING_MOSAIC_WHOLE_ARCHIVE_SUPPORTED TRUE)
  set(CMAKE_LINK_LIBRARY_MOSAIC_WHOLE_ARCHIVE_ATTRIBUTES
    LIBRARY_TYPE=STATIC DEDUPLICATION=YES OVERRIDE=DEFAULT)
endif()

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
  set(_whole_archive WHOLE_ARCHIVE)
  if(MINGW)
    set(_whole_archive MOSAIC_WHOLE_ARCHIVE)
  endif()
  list(JOIN ARGN "," _libraries)
  target_link_libraries(${target} PRIVATE "$<LINK_LIBRARY:${_whole_archive},${_libraries}>")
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
