include_guard(GLOBAL)

include(GNUInstallDirs)

# Never append a debug postfix to Mosaic or FetchContent libraries.
set(CMAKE_DEBUG_POSTFIX "" CACHE STRING "No debug postfix on Mosaic libraries" FORCE)

# Target platform identification.
# Cross-compile or console toolchain files may predefine MOSAIC_PLATFORM_NAME and MOSAIC_PLATFORM_DEF.
if(NOT DEFINED MOSAIC_PLATFORM_NAME OR NOT DEFINED MOSAIC_PLATFORM_DEF)
  if(WIN32)
    set(MOSAIC_PLATFORM_NAME "Windows")
    set(MOSAIC_PLATFORM_DEF  "MOSAIC_PLATFORM_WINDOWS")
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(MOSAIC_PLATFORM_NAME "macOS")
    set(MOSAIC_PLATFORM_DEF  "MOSAIC_PLATFORM_MACOS")
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(MOSAIC_PLATFORM_NAME "Linux")
    set(MOSAIC_PLATFORM_DEF  "MOSAIC_PLATFORM_LINUX")
  else()
    message(FATAL_ERROR
      "Unsupported target platform '${CMAKE_SYSTEM_NAME}'. "
      "Provide MOSAIC_PLATFORM_NAME and MOSAIC_PLATFORM_DEF in your toolchain file to add a port.")
  endif()
endif()

# Validate C++23-capable compiler family and minimum version (<format> requires GCC >= 13, Clang >= 17).
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang|GNU|MSVC)$")
  message(FATAL_ERROR
    "Unsupported C++ compiler '${CMAKE_CXX_COMPILER_ID}'. "
    "Supported compilers: Clang, AppleClang, GNU, MSVC.")
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "13.0")
  message(FATAL_ERROR
    "GCC ${CMAKE_CXX_COMPILER_VERSION} is too old for Mosaic C++23 (<format>). "
    "GCC 13.0 or newer is required.")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "17.0")
  message(FATAL_ERROR
    "Clang ${CMAKE_CXX_COMPILER_VERSION} is too old for Mosaic C++23 (<format>). "
    "Clang 17.0 or newer is required.")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "16.0")
  message(FATAL_ERROR
    "AppleClang ${CMAKE_CXX_COMPILER_VERSION} is too old for Mosaic C++23 (<expected>, <format>). "
    "Xcode 16 (AppleClang 16.0) or newer is required.")
endif()

# Standard build tree settings.
set(MOSAIC_ENGINE_ROOT "${PROJECT_SOURCE_DIR}/engine")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib")

if(MOSAIC_SHARED_LIBS)
  # Vendor static libraries are linked into the engine's shared libraries.
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  if(APPLE)
    set(CMAKE_MACOSX_RPATH ON)
    set(CMAKE_INSTALL_RPATH "@loader_path;@loader_path/../${CMAKE_INSTALL_LIBDIR}")
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME MATCHES "BSD")
    set(CMAKE_INSTALL_RPATH "$ORIGIN;$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
  endif()
endif()

# Resolve git short hash for build metadata. Captured at configure time and compiled into
# engine/src/base/version.cpp only, so a new commit does not rebuild the engine.
find_package(Git QUIET)
if(Git_FOUND)
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE MOSAIC_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
endif()
if(NOT MOSAIC_GIT_HASH)
  set(MOSAIC_GIT_HASH "unknown")
endif()
