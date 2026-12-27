# The bottom compiled library: logging, checks, version, and console output.
if(WIN32)
  set(MOSAIC_CONSOLE_SRC console_win32.cpp)
else()
  set(MOSAIC_CONSOLE_SRC console_posix.cpp)
endif()

mosaic_add_module(
  NAME base
  SOURCES
    check.cpp
    logging.cpp
    version.cpp
    ${MOSAIC_CONSOLE_SRC}
)

# <mosaic/base/version.hpp> is generated from VERSION and installed with the other base headers.
set(base_generated_include "${PROJECT_BINARY_DIR}/generated/include")
configure_file(
  "${MOSAIC_ENGINE_ROOT}/include/mosaic/base/version.hpp.in"
  "${base_generated_include}/mosaic/base/version.hpp"
  @ONLY NEWLINE_STYLE LF
)
target_include_directories(mosaic_base PUBLIC $<BUILD_INTERFACE:${base_generated_include}>)
target_sources(mosaic_base
  PUBLIC
    FILE_SET HEADERS
    BASE_DIRS "${base_generated_include}"
    FILES "${base_generated_include}/mosaic/base/version.hpp"
)
set_property(SOURCE version.cpp APPEND PROPERTY COMPILE_DEFINITIONS
  MOSAIC_GIT_HASH="${MOSAIC_GIT_HASH}")
