include_guard(GLOBAL)

# Prohibit in-source builds without restricting generator type or build directory layout.
if(PROJECT_SOURCE_DIR STREQUAL PROJECT_BINARY_DIR)
  message(FATAL_ERROR
    "In-source builds are prohibited. Configure an out-of-source build directory "
    "(for example: `cmake --preset linux-gcc14-debug` or `cmake -B build`).")
endif()

# Default single-config generators to Debug while allowing multi-config generators freely.
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build configuration (Debug, RelWithDebInfo, Release, MinSizeRel)" FORCE)
endif()

# One MOSAIC_ENABLE_* option for each optional module ("pay only for what you use").
include(ModuleTable)

# Other features.
option(MOSAIC_ENABLE_TRACY      "Enable Tracy profiler instrumentation" OFF)
option(MOSAIC_ENABLE_IMPORTERS  "Development-only source importers (.fbx/.obj via Assimp)" ON)
option(MOSAIC_ENABLE_FILE_WATCHER "Development-only asset hot reload (AsyncAssetLoader::WatchDirectory)" ON)
option(MOSAIC_ENABLE_SLANG_SHADERS "Compile offline Slang shaders to .spv and .spv.json" ON)

# Build and determinism toggles.
option(MOSAIC_BUILD_TESTS       "Build automated unit, contract, and integration tests" ON)
option(MOSAIC_BUILD_TOOLS       "Build offline CLI tools (mosaic-cook)" ON)
option(MOSAIC_BUILD_EXAMPLES    "Build the programs in examples/" ${PROJECT_IS_TOP_LEVEL})
option(MOSAIC_BUILD_LIBFUZZERS  "Also build tests/fuzz as libFuzzer binaries (Clang only)" OFF)
option(MOSAIC_DETERMINISTIC_FP  "Enforce deterministic floating-point contraction rules (-ffp-contract=off)" OFF)
option(MOSAIC_PCH "Precompile standard library headers for first-party targets" ${PROJECT_IS_TOP_LEVEL})

# RHI backend: every directory in engine/src/rhi with a backend.cmake.
file(GLOB _backends CONFIGURE_DEPENDS RELATIVE "${PROJECT_SOURCE_DIR}/engine/src/rhi"
  "${PROJECT_SOURCE_DIR}/engine/src/rhi/*/backend.cmake")
list(TRANSFORM _backends REPLACE "/backend.cmake$" "")
set(_default_backend null)
if(MOSAIC_ENABLE_GFX)
  set(_default_backend vulkan)
endif()
set(MOSAIC_RHI_BACKEND ${_default_backend} CACHE STRING "Graphics RHI backend")
set_property(CACHE MOSAIC_RHI_BACKEND PROPERTY STRINGS ${_backends})
if(NOT MOSAIC_ENABLE_RHI)
  set(MOSAIC_RHI_BACKEND null)
elseif(NOT MOSAIC_RHI_BACKEND IN_LIST _backends)
  message(FATAL_ERROR "Unknown MOSAIC_RHI_BACKEND='${MOSAIC_RHI_BACKEND}'. Expected one of: ${_backends}.")
endif()

# Linkage model.
set(MOSAIC_LINK_MODE "STATIC" CACHE STRING "Mosaic module linkage: STATIC or SHARED")
set_property(CACHE MOSAIC_LINK_MODE PROPERTY STRINGS STATIC SHARED)

# Sanitizer selection.
set(MOSAIC_SANITIZE "" CACHE STRING
  "Sanitizer preset: empty, address, undefined, address,undefined, or thread")
set_property(CACHE MOSAIC_SANITIZE PROPERTY STRINGS "" address undefined "address,undefined" thread)

# Validate option values.
if(NOT MOSAIC_LINK_MODE STREQUAL "STATIC" AND NOT MOSAIC_LINK_MODE STREQUAL "SHARED")
  message(FATAL_ERROR "MOSAIC_LINK_MODE must be STATIC or SHARED (got '${MOSAIC_LINK_MODE}').")
endif()

if(MOSAIC_SANITIZE AND NOT MOSAIC_SANITIZE MATCHES "^(address|undefined|address,undefined|thread)$")
  message(FATAL_ERROR
    "Unsupported MOSAIC_SANITIZE='${MOSAIC_SANITIZE}'. "
    "Expected one of: address, undefined, address,undefined, thread.")
endif()

# Normalized internal booleans.
if(MOSAIC_LINK_MODE STREQUAL "SHARED")
  set(MOSAIC_SHARED_LIBS ON)
else()
  set(MOSAIC_SHARED_LIBS OFF)
endif()

function(mosaic_print_build_summary)
  get_property(_enabled_mods GLOBAL PROPERTY MOSAIC_ENABLED_MODULES)
  if(CMAKE_CONFIGURATION_TYPES)
    set(_cfg_desc "Multi-Config (${CMAKE_CONFIGURATION_TYPES})")
  else()
    set(_cfg_desc "${CMAKE_BUILD_TYPE}")
  endif()
  message(STATUS "=== Mosaic SDK Build Configuration ===")
  message(STATUS "  Version / Link  : ${PROJECT_VERSION} / ${MOSAIC_LINK_MODE}")
  message(STATUS "  Configuration   : ${_cfg_desc}")
  message(STATUS "  Compiler / OS   : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} / ${CMAKE_SYSTEM_NAME}")
  message(STATUS "  RHI / Shaders   : ${MOSAIC_RHI_BACKEND} / slang")
  message(STATUS "  Flags / Targets : det_fp=${MOSAIC_DETERMINISTIC_FP} sanitize=${MOSAIC_SANITIZE} tools=${MOSAIC_BUILD_TOOLS} tests=${MOSAIC_BUILD_TESTS} examples=${MOSAIC_BUILD_EXAMPLES}")
  message(STATUS "  Enabled modules : ${_enabled_mods}")
  message(STATUS "=====================================")
endfunction()
