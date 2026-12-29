include_guard(GLOBAL)

if(TARGET vendor::zlib)
  return()
endif()

if(DEFINED ZLIB_LIBRARY AND ZLIB_LIBRARY STREQUAL "zlibstatic")
  unset(ZLIB_FOUND CACHE)
  unset(ZLIB_INCLUDE_DIR CACHE)
  unset(ZLIB_LIBRARY CACHE)
  unset(ZLIB_LIBRARIES CACHE)
endif()

# A sanitizer only sees into the zlib that this build compiles.
if(NOT MOSAIC_SANITIZE)
  find_package(ZLIB QUIET)
endif()
if(ZLIB_FOUND)
  set(MOSAIC_SDK_BUNDLED_ZLIB OFF CACHE INTERNAL "Mosaic SDK ships bundled FetchContent zlib archive" FORCE)
  set(MOSAIC_SDK_BUNDLED_ZLIB_FILE "" CACHE INTERNAL "Bundled zlib archive filename" FORCE)
  add_library(vendor_zlib INTERFACE)
  target_link_libraries(vendor_zlib INTERFACE ZLIB::ZLIB)
  add_library(vendor::zlib ALIAS vendor_zlib)
  install(TARGETS vendor_zlib EXPORT MosaicTargets)
  return()
endif()

set(MOSAIC_ZLIB_VERSION "1.3.1")
include(FetchContent)

if(FETCHCONTENT_BASE_DIR)
  set(_mosaic_deps_dir "${FETCHCONTENT_BASE_DIR}")
else()
  set(_mosaic_deps_dir "${CMAKE_BINARY_DIR}/_deps")
endif()

set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SKIP_INSTALL_ALL ON)
set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)

if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM OR CMAKE_POLICY_VERSION_MINIMUM STREQUAL "")
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()

message(STATUS "zlib (${MOSAIC_ZLIB_VERSION}): configuring static library via FetchContent into ${_mosaic_deps_dir}/")
FetchContent_Declare(
  zlib
  URL            "https://github.com/madler/zlib/releases/download/v${MOSAIC_ZLIB_VERSION}/zlib-${MOSAIC_ZLIB_VERSION}.tar.gz"
  URL_HASH       SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
  SOURCE_DIR     "${_mosaic_deps_dir}/zlib-src"
  BINARY_DIR     "${CMAKE_BINARY_DIR}/_deps/zlib-build"
)
FetchContent_MakeAvailable(zlib)

foreach(_mosaic_zlib_tgt IN ITEMS zlib zlibstatic)
  if(TARGET ${_mosaic_zlib_tgt})
    set_target_properties(${_mosaic_zlib_tgt} PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES
        "$<BUILD_INTERFACE:${zlib_SOURCE_DIR}>;$<BUILD_INTERFACE:${zlib_BINARY_DIR}>"
    )
  endif()
endforeach()

if(TARGET zlibstatic)
  mosaic_apply_vendor_opt(zlibstatic)
  set_target_properties(zlibstatic PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(zlibstatic PRIVATE "${zlib_SOURCE_DIR}" "${zlib_BINARY_DIR}")
  if(NOT TARGET ZLIB::ZLIB)
    add_library(ZLIB::ZLIB ALIAS zlibstatic)
  endif()
  set(ZLIB_FOUND TRUE)
  set(ZLIB_INCLUDE_DIR "${zlib_SOURCE_DIR}")
  set(ZLIB_LIBRARY zlibstatic)
  set(ZLIB_LIBRARIES zlibstatic)
  if(NOT MOSAIC_SHARED_LIBS)
    set(MOSAIC_SDK_BUNDLED_ZLIB ON CACHE INTERNAL "Mosaic SDK ships bundled FetchContent zlib archive" FORCE)
    set(MOSAIC_SDK_BUNDLED_ZLIB_FILE "${CMAKE_STATIC_LIBRARY_PREFIX}mosaic_zlib${CMAKE_STATIC_LIBRARY_SUFFIX}" CACHE INTERNAL "Bundled zlib archive filename" FORCE)
    install(FILES "$<TARGET_FILE:zlibstatic>"
      DESTINATION "${CMAKE_INSTALL_LIBDIR}"
      RENAME "${MOSAIC_SDK_BUNDLED_ZLIB_FILE}"
    )
  else()
    set(MOSAIC_SDK_BUNDLED_ZLIB OFF CACHE INTERNAL "Mosaic SDK ships bundled FetchContent zlib archive" FORCE)
    set(MOSAIC_SDK_BUNDLED_ZLIB_FILE "" CACHE INTERNAL "Bundled zlib archive filename" FORCE)
  endif()
endif()

add_library(vendor_zlib INTERFACE)
# MosaicConfig.cmake defines mosaic::bundled_zlib. ZLIB::ZLIB cannot be named here: it aliases
# zlibstatic in this build, and CMake would export the alias target instead of the name.
if(NOT MOSAIC_SHARED_LIBS)
  target_link_libraries(vendor_zlib INTERFACE $<BUILD_INTERFACE:zlibstatic> $<INSTALL_INTERFACE:mosaic::bundled_zlib>)
  install(TARGETS vendor_zlib EXPORT MosaicTargets)
else()
  target_link_libraries(vendor_zlib INTERFACE $<BUILD_INTERFACE:zlibstatic>)
endif()
target_include_directories(vendor_zlib SYSTEM INTERFACE
  $<BUILD_INTERFACE:${zlib_SOURCE_DIR}>
  $<BUILD_INTERFACE:${zlib_BINARY_DIR}>
)
add_library(vendor::zlib ALIAS vendor_zlib)