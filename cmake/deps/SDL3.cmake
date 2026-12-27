include_guard(GLOBAL)

if(NOT MOSAIC_ENABLE_GFX)
  return()
endif()

if(TARGET vendor::sdl3)
  return()
endif()

set(MOSAIC_SDL3_VERSION "release-3.4.22")

include(FetchContent)

if(FETCHCONTENT_BASE_DIR)
  set(_mosaic_deps_dir "${FETCHCONTENT_BASE_DIR}")
else()
  set(_mosaic_deps_dir "${CMAKE_BINARY_DIR}/_deps")
endif()

# Keep SDL3 strictly minimal: static video/events/gamepad + Vulkan surface only.
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
if(MOSAIC_SHARED_LIBS)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
else()
  set(SDL_INSTALL ON CACHE BOOL "" FORCE)
endif()
set(SDL_UNINSTALL OFF CACHE BOOL "" FORCE)
set(SDL_AUDIO OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
set(SDL_RENDER OFF CACHE BOOL "" FORCE)
set(SDL_GPU OFF CACHE BOOL "" FORCE)
set(SDL_VULKAN ON CACHE BOOL "" FORCE)
set(SDL_OPENGL OFF CACHE BOOL "" FORCE)
set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
set(SDL_DIALOG OFF CACHE BOOL "" FORCE)
set(SDL_TRAY OFF CACHE BOOL "" FORCE)
set(SDL_HAPTIC OFF CACHE BOOL "" FORCE)
set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
set(SDL_POWER OFF CACHE BOOL "" FORCE)

message(STATUS "SDL3 (${MOSAIC_SDL3_VERSION}): configuring static PAL via FetchContent into ${_mosaic_deps_dir}/")
FetchContent_Declare(
  sdl3
  GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
  GIT_TAG        ${MOSAIC_SDL3_VERSION}
  GIT_SHALLOW    TRUE
  SOURCE_DIR     "${_mosaic_deps_dir}/sdl3-src"
  BINARY_DIR     "${CMAKE_BINARY_DIR}/_deps/sdl3-build"
)
FetchContent_MakeAvailable(sdl3)

add_library(vendor_sdl3 INTERFACE)
target_link_libraries(vendor_sdl3 INTERFACE $<BUILD_INTERFACE:SDL3::SDL3-static> $<INSTALL_INTERFACE:SDL3::SDL3-static>)
# Mark SDL3 headers as SYSTEM so strict first-party warning flags never fire on vendor headers.
get_target_property(_sdl3_inc SDL3::SDL3-static INTERFACE_INCLUDE_DIRECTORIES)
if(_sdl3_inc)
  target_include_directories(vendor_sdl3 SYSTEM INTERFACE $<BUILD_INTERFACE:${_sdl3_inc}>)
endif()
add_library(vendor::sdl3 ALIAS vendor_sdl3)
if(NOT MOSAIC_SHARED_LIBS)
  install(TARGETS vendor_sdl3 EXPORT MosaicTargets)
endif()
