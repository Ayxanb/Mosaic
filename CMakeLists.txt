cmake_minimum_required(VERSION 3.25)

# VERSION is the single source of the engine version. Each component is a u16 without leading
# zeros, as ParseSemVer requires.
set(_mosaic_version_file "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_mosaic_version_file}")
file(STRINGS "${_mosaic_version_file}" _mosaic_version)
set(_mosaic_component "(0|[1-9][0-9]*)")
if(NOT _mosaic_version MATCHES "^${_mosaic_component}\\.${_mosaic_component}\\.${_mosaic_component}$"
    OR CMAKE_MATCH_1 GREATER 65535
    OR CMAKE_MATCH_2 GREATER 65535
    OR CMAKE_MATCH_3 GREATER 65535)
  message(FATAL_ERROR
    "${_mosaic_version_file} must hold one MAJOR.MINOR.PATCH line, not '${_mosaic_version}'.")
endif()

project(Mosaic VERSION "${_mosaic_version}" LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

include(MosaicOptions)
include(Platform)
include(CompilerFlags)
include(MosaicModule)
include(QualityGates)

# Coverage instrumentation has to reach the engine libraries, not only the harnesses.
if(MOSAIC_BUILD_LIBFUZZERS)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR MSVC)
    message(FATAL_ERROR "MOSAIC_BUILD_LIBFUZZERS=ON needs Clang with libFuzzer.")
  endif()
  add_compile_options(-fsanitize=fuzzer-no-link)
endif()
add_subdirectory(engine)

if(MOSAIC_BUILD_TOOLS)
  add_subdirectory(tools)
endif()

if(MOSAIC_ENABLE_GFX AND MOSAIC_ENABLE_SLANG_SHADERS)
  include(SlangShaders)
  mosaic_add_engine_slang_shaders()
endif()

if(MOSAIC_BUILD_EXAMPLES)
  # Adds an example only when every target it needs is part of this build.
  function(mosaic_add_example name)
    foreach(_target IN LISTS ARGN)
      if(NOT TARGET ${_target})
        message(STATUS "Mosaic: example ${name} skipped (needs ${_target})")
        return()
      endif()
    endforeach()
    add_subdirectory(examples/${name})
  endfunction()

  if(MOSAIC_ENABLE_SLANG_SHADERS)
    mosaic_add_example(hello_2d mosaic_cook mosaic::ecs mosaic::gfx_2d mosaic::ui)
    mosaic_add_example(hello_3d mosaic_cook mosaic::ecs mosaic::gfx_3d)
    mosaic_add_example(vulkan_sandbox mosaic_cook mosaic::ecs mosaic::gfx_3d)
    mosaic_add_example(fps_sample mosaic_cook mosaic::ai mosaic::audio mosaic::ecs mosaic::gfx_3d
      mosaic::input mosaic::physics mosaic::scene mosaic::stats)
    mosaic_add_example(tps_sample mosaic_cook mosaic::ai mosaic::animation mosaic::audio mosaic::ecs
      mosaic::gfx_3d mosaic::input mosaic::physics mosaic::stats)
  endif()
  mosaic_add_example(dedicated_server mosaic::ecs mosaic::scene)

  if(NOT MOSAIC_ENABLE_GFX)
    add_executable(mosaic_headless examples/headless/main.cpp)
    target_link_libraries(mosaic_headless PRIVATE mosaic::app)
  endif()
endif()
if(MOSAIC_BUILD_TESTS)
  enable_testing()
  if(TARGET mosaic_headless)
    add_test(NAME headless_app COMMAND mosaic_headless)
  endif()
  if(TARGET mosaic_dedicated_server)
    add_test(NAME dedicated_server
      COMMAND mosaic_dedicated_server --max-frames 240 --target-fps 0
        --rules $<TARGET_FILE:mosaic_server_rules>)
  endif()
  add_subdirectory(tests)
endif()

# Relocatable SDK package configuration (find_package(Mosaic CONFIG REQUIRED)).
include(CMakePackageConfigHelpers)

# MosaicConfig.cmake re-creates every feature flag the SDK was built with.
set(MOSAIC_SDK_FEATURE_FLAGS "")
foreach(_feature IN LISTS MOSAIC_MODULE_OPTIONS ITEMS TRACY IMPORTERS FILE_WATCHER SLANG_SHADERS)
  if(MOSAIC_ENABLE_${_feature})
    string(APPEND MOSAIC_SDK_FEATURE_FLAGS "set(MOSAIC_ENABLE_${_feature} ON)\n")
  else()
    string(APPEND MOSAIC_SDK_FEATURE_FLAGS "set(MOSAIC_ENABLE_${_feature} OFF)\n")
  endif()
endforeach()

# The external packages each module links follow from the module table.
foreach(_module IN ITEMS platform assets rhi)
  mosaic_modules_using(${_module} MOSAIC_SDK_USES_${_module})
endforeach()
get_property(MOSAIC_RHI_SDK_PACKAGE GLOBAL PROPERTY MOSAIC_RHI_SDK_PACKAGE)
get_property(MOSAIC_RHI_SDK_TARGET GLOBAL PROPERTY MOSAIC_RHI_SDK_TARGET)

configure_package_config_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/MosaicConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/MosaicConfig.cmake"
  INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Mosaic"
)

# While the major version is 0 every minor release may break the API.
if(PROJECT_VERSION_MAJOR EQUAL 0)
  set(_mosaic_compatibility SameMinorVersion)
else()
  set(_mosaic_compatibility SameMajorVersion)
endif()
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/MosaicConfigVersion.cmake"
  VERSION "${PROJECT_VERSION}"
  COMPATIBILITY ${_mosaic_compatibility}
)

install(FILES cmake/deps/Slang.cmake DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Mosaic/deps")
install(EXPORT MosaicTargets
  FILE MosaicTargets.cmake
  NAMESPACE mosaic::
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Mosaic"
)

install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/MosaicConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/MosaicConfigVersion.cmake"
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/MosaicGame.cmake"
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SlangShaders.cmake"
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Mosaic"
)

mosaic_print_build_summary()

if(MOSAIC_ENABLE_GFX)
  install(DIRECTORY engine/assets/shaders_slang DESTINATION "${CMAKE_INSTALL_DATADIR}/mosaic/assets")
  # An SDK without its compiled shaders builds games that fail at start, so a missing directory is an
  # error unless the shaders were turned off.
  if(MOSAIC_ENABLE_SLANG_SHADERS AND MOSAIC_BUILD_TOOLS)
    set(_shaders_optional "")
  else()
    set(_shaders_optional OPTIONAL)
  endif()
  install(DIRECTORY "${PROJECT_BINARY_DIR}/bin/content/engine/assets/shaders"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/mosaic/content/engine/assets"
    ${_shaders_optional}
  )
endif()

configure_file("engine/assets/pack.json" "${PROJECT_BINARY_DIR}/bin/content/engine/pack.json" COPYONLY)
install(FILES LICENSE THIRD_PARTY_LICENSES.md DESTINATION "${CMAKE_INSTALL_DATADIR}/mosaic")
install(FILES "engine/assets/pack.json" DESTINATION "${CMAKE_INSTALL_DATADIR}/mosaic/content/engine")
