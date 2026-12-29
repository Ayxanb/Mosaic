include_guard(GLOBAL)

define_property(GLOBAL PROPERTY MOSAIC_ENABLED_MODULES
  BRIEF_DOCS "Enabled Mosaic SDK module names in build order"
  FULL_DOCS  "Tracks enabled first-party Mosaic modules for build summaries and SDK packaging.")

define_property(GLOBAL PROPERTY MOSAIC_ENABLED_MODULE_TARGETS
  BRIEF_DOCS "Enabled Mosaic SDK CMake target names"
  FULL_DOCS  "Tracks all compiled and header-only Mosaic module targets.")

# Uniform SDK module registration helper.
# Usage:
#   mosaic_add_module(
#     NAME <module_name>
#     [HEADER_ONLY]
#     [TARGET_NAME <custom_target_name>]
#     [NO_MOSAIC_ALIAS]
#     [INTERNAL_SRC_ACCESS]
#     [SOURCES <src1> ...]
#     [PUBLIC_HEADERS <hdr1> ...]
#     [PUBLIC_DEPS <dep1> ...]
#     [PRIVATE_DEPS <dep1> ...]
#     [INCLUDE_DIRS <dir1> ...]
#     [SYSTEM_PRIVATE_INCLUDES <dir1> ...]
#     [COMPILE_DEFS <def1> ...]
#   )
function(mosaic_add_module)
  set(options HEADER_ONLY INTERNAL_SRC_ACCESS NO_MOSAIC_ALIAS)
  set(one_value_args NAME TARGET_NAME)
  set(multi_value_args SOURCES PUBLIC_HEADERS PUBLIC_DEPS PRIVATE_DEPS INCLUDE_DIRS SYSTEM_PRIVATE_INCLUDES COMPILE_DEFS)
  cmake_parse_arguments(PARSE_ARGV 0 MOD "${options}" "${one_value_args}" "${multi_value_args}")

  if(NOT MOD_NAME)
    message(FATAL_ERROR "mosaic_add_module(): NAME is required.")
  endif()
  if(MOD_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "mosaic_add_module(${MOD_NAME}): unexpected arguments: ${MOD_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT MOD_HEADER_ONLY AND NOT MOD_SOURCES)
    message(FATAL_ERROR "mosaic_add_module(${MOD_NAME}): provide SOURCES or specify HEADER_ONLY.")
  endif()

  if(NOT MOD_NAME IN_LIST MOSAIC_MODULES)
    message(FATAL_ERROR "mosaic_add_module(${MOD_NAME}): add the module to engine/modules.json.")
  endif()
  foreach(_dep IN LISTS MOD_PUBLIC_DEPS MOD_PRIVATE_DEPS)
    if(_dep MATCHES "^mosaic::(.+)$" AND NOT CMAKE_MATCH_1 IN_LIST MOSAIC_MODULE_${MOD_NAME}_REQUIRES)
      message(FATAL_ERROR
        "mosaic_add_module(${MOD_NAME}): links ${_dep}, which engine/modules.json does not let it use.")
    endif()
  endforeach()

  if(MOD_TARGET_NAME)
    set(_tgt "${MOD_TARGET_NAME}")
  else()
    set(_tgt "mosaic_${MOD_NAME}")
  endif()

  file(GLOB_RECURSE _pub_headers CONFIGURE_DEPENDS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/${MOD_NAME}/*.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/${MOD_NAME}/*.h"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/${MOD_NAME}/*.inl")
  list(APPEND _pub_headers ${MOD_PUBLIC_HEADERS})
  list(REMOVE_DUPLICATES _pub_headers)

  if(MOD_HEADER_ONLY)
    add_library(${_tgt} INTERFACE)
    target_link_libraries(${_tgt} INTERFACE mosaic_build_config ${MOD_PUBLIC_DEPS})
    target_include_directories(${_tgt}
      INTERFACE
        $<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )
    if(_pub_headers)
      target_sources(${_tgt}
        INTERFACE
          FILE_SET HEADERS
          BASE_DIRS "${MOSAIC_ENGINE_ROOT}/include"
          FILES ${_pub_headers}
      )
    endif()
    if(MOD_INCLUDE_DIRS)
      foreach(_inc IN LISTS MOD_INCLUDE_DIRS)
        target_include_directories(${_tgt} INTERFACE $<BUILD_INTERFACE:${_inc}>)
      endforeach()
    endif()
    if(MOSAIC_SHARED_LIBS)
      target_compile_definitions(${_tgt} INTERFACE MOSAIC_SHARED_BUILD=1)
    endif()
    if(MOD_COMPILE_DEFS)
      target_compile_definitions(${_tgt} INTERFACE ${MOD_COMPILE_DEFS})
    endif()
  else()
    if(MOSAIC_SHARED_LIBS)
      add_library(${_tgt} SHARED ${MOD_SOURCES})
    else()
      add_library(${_tgt} STATIC ${MOD_SOURCES})
    endif()

    set_property(TARGET ${_tgt} PROPERTY POSITION_INDEPENDENT_CODE ON)
    mosaic_apply_common_target(${_tgt})
    target_link_libraries(${_tgt} PUBLIC mosaic_build_config)
    mosaic_apply_config_opt(${_tgt})

    if(MOSAIC_SHARED_LIBS)
      string(TOUPPER "${MOD_NAME}" _mod_upper)
      string(REPLACE "-" "_" _mod_upper "${_mod_upper}")
      target_compile_definitions(${_tgt}
        PUBLIC MOSAIC_SHARED_BUILD=1
        PRIVATE "MOSAIC_${_mod_upper}_EXPORTS=1"
      )
      # DLLs export only what the macros mark; give shared objects the same surface, and make a
      # missing link dependency fail here as it does on Windows.
      if(NOT WIN32)
        set_target_properties(${_tgt} PROPERTIES
          CXX_VISIBILITY_PRESET hidden
          VISIBILITY_INLINES_HIDDEN ON
        )
        if(NOT MOSAIC_SANITIZE AND NOT APPLE) # ld64 already rejects undefined symbols
          target_link_options(${_tgt} PRIVATE -Wl,--no-undefined)
        endif()
      endif()
    endif()

    target_compile_definitions(${_tgt} PRIVATE
      MOSAIC_BUILD_CONFIG="$<CONFIG>"
      ${MOD_COMPILE_DEFS}
    )

    target_include_directories(${_tgt}
      PUBLIC
        $<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    if(_pub_headers)
      target_sources(${_tgt}
        PUBLIC
          FILE_SET HEADERS
          BASE_DIRS "${MOSAIC_ENGINE_ROOT}/include"
          FILES ${_pub_headers}
      )
    endif()
    if(MOD_INCLUDE_DIRS)
      foreach(_inc IN LISTS MOD_INCLUDE_DIRS)
        target_include_directories(${_tgt} PUBLIC $<BUILD_INTERFACE:${_inc}>)
      endforeach()
    endif()
    if(MOD_INTERNAL_SRC_ACCESS)
      target_include_directories(${_tgt} PRIVATE "${MOSAIC_ENGINE_ROOT}/src")
    endif()
    if(MOD_SYSTEM_PRIVATE_INCLUDES)
      target_include_directories(${_tgt} SYSTEM PRIVATE ${MOD_SYSTEM_PRIVATE_INCLUDES})
    endif()

    if(MOD_PUBLIC_DEPS)
      target_link_libraries(${_tgt} PUBLIC ${MOD_PUBLIC_DEPS})
    endif()
    if(MOD_PRIVATE_DEPS)
      target_link_libraries(${_tgt} PRIVATE ${MOD_PRIVATE_DEPS})
    endif()
  endif()

  set_target_properties(${_tgt} PROPERTIES EXPORT_NAME "${MOD_NAME}")
  if(NOT MOD_NO_MOSAIC_ALIAS AND NOT TARGET mosaic::${MOD_NAME})
    add_library(mosaic::${MOD_NAME} ALIAS ${_tgt})
  endif()

  set(_install_file_sets "")
  if(_pub_headers)
    set(_install_file_sets FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
  endif()

  install(TARGETS ${_tgt}
    EXPORT MosaicTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    ${_install_file_sets}
  )

  set_property(GLOBAL APPEND PROPERTY MOSAIC_ENABLED_MODULES "${MOD_NAME}")
  set_property(GLOBAL APPEND PROPERTY MOSAIC_ENABLED_MODULE_TARGETS "${_tgt}")
endfunction()

function(mosaic_add_header_module name)
  mosaic_add_module(NAME "${name}" HEADER_ONLY ${ARGN})
endfunction()
