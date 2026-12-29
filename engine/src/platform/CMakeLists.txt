set(MOSAIC_PLATFORM_SRCS
  events.cpp
  filesystem.cpp
)

set(MOSAIC_PLATFORM_PRIV_DEPS "")

if(WIN32)
  list(APPEND MOSAIC_PLATFORM_SRCS
    windows/file_watcher.cpp
    windows/platform.cpp
    windows/process.cpp
    windows/shared_library.cpp
    windows/thread_win32.cpp
    windows/virtual_memory.cpp
  )
  list(APPEND MOSAIC_PLATFORM_PRIV_DEPS winmm)
else()
  list(APPEND MOSAIC_PLATFORM_SRCS
    posix/file_watcher.cpp
    posix/platform.cpp
    posix/process.cpp
    posix/shared_library.cpp
    posix/thread_posix.cpp
    posix/virtual_memory.cpp
  )
  if(UNIX AND NOT APPLE)
    list(APPEND MOSAIC_PLATFORM_PRIV_DEPS dl)
  endif()
endif()

if(MOSAIC_ENABLE_GFX)
  list(APPEND MOSAIC_PLATFORM_SRCS
    sdl3/gamepad_sdl3.cpp
    sdl3/input_sdl3.cpp
    sdl3/window_sdl3.cpp
  )
  if(MOSAIC_RHI_IS_VULKAN)
    list(APPEND MOSAIC_PLATFORM_SRCS sdl3/surface_vulkan.cpp)
  else()
    list(APPEND MOSAIC_PLATFORM_SRCS sdl3/surface_null.cpp)
  endif()
  if(MOSAIC_SHARED_LIBS)
    list(APPEND MOSAIC_PLATFORM_PRIV_DEPS $<BUILD_INTERFACE:vendor::sdl3>)
  else()
    list(APPEND MOSAIC_PLATFORM_PRIV_DEPS vendor::sdl3)
  endif()
  if(WIN32)
    list(APPEND MOSAIC_PLATFORM_SRCS windows/window_backdrop.cpp)
    list(APPEND MOSAIC_PLATFORM_PRIV_DEPS dwmapi)
  endif()
else()
  list(APPEND MOSAIC_PLATFORM_SRCS
    headless/window_stub.cpp
  )
endif()

mosaic_add_module(
  NAME platform
  SOURCES ${MOSAIC_PLATFORM_SRCS}
  PUBLIC_DEPS mosaic::base
  PRIVATE_DEPS ${MOSAIC_PLATFORM_PRIV_DEPS}
)
