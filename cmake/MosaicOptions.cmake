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

# Core SDK feature toggles ("pay only for what you use").
option(MOSAIC_ENABLE_ECS        "Build ECS, serialization, and world modules" ON)
option(MOSAIC_ENABLE_SCENE      "Build scene hierarchy and prefab instantiation module" ON)
option(MOSAIC_ENABLE_RHI        "Build low-level graphics RHI module (Vulkan / Null)" ON)
option(MOSAIC_ENABLE_GFX        "Build unified FrameGraph render pipeline module" ON)
option(MOSAIC_ENABLE_GFX_2D     "Build 2D sprite/tile rendering passes" ON)
option(MOSAIC_ENABLE_GFX_3D     "Build 3D PBR mesh/lighting rendering passes" ON)
option(MOSAIC_ENABLE_UI         "Build headless-safe UI layout, styling, and widget module" ON)
option(MOSAIC_ENABLE_PHYSICS    "Build Jolt Physics module" ON)
option(MOSAIC_ENABLE_AUDIO      "Build miniaudio spatial/bus audio module" ON)
option(MOSAIC_ENABLE_ANIMATION  "Build headless-safe skeletal animation and blend graph module" ON)
option(MOSAIC_ENABLE_ANIM_GFX   "Build optional GPU skinning bridge (mosaic::anim_gfx)" ON)
option(MOSAIC_ENABLE_AI         "Build Recast/Detour navigation and behavior-tree AI module" ON)
option(MOSAIC_ENABLE_INPUT      "Build input action mapping module" ON)
option(MOSAIC_ENABLE_STATS      "Build frame and runtime statistics module" ON)
option(MOSAIC_ENABLE_TRACY      "Enable Tracy profiler instrumentation" OFF)
option(MOSAIC_ENABLE_IMPORTERS  "Development-only source importers (.fbx/.obj via Assimp)" ON)
option(MOSAIC_ENABLE_FILE_WATCHER "Development-only asset hot reload (AsyncAssetLoader::WatchDirectory)" ON)
option(MOSAIC_ENABLE_SLANG_SHADERS "Compile offline Slang shaders to .spv and .spv.json" ON)

# Build and determinism toggles.
option(MOSAIC_BUILD_TESTS       "Build automated unit, contract, and integration tests" ON)
option(MOSAIC_BUILD_TOOLS       "Build offline CLI tools (mosaic-cook)" ON)
option(MOSAIC_BUILD_LIBFUZZERS  "Also build tests/fuzz as libFuzzer binaries (Clang only)" OFF)
option(MOSAIC_DETERMINISTIC_FP  "Enforce deterministic floating-point contraction rules (-ffp-contract=off)" OFF)

# RHI backend selection (Vulkan when RHI + GFX are enabled; Null otherwise).
set(_mosaic_default_rhi_backend "vulkan")
if(NOT MOSAIC_ENABLE_RHI OR NOT MOSAIC_ENABLE_GFX)
  set(_mosaic_default_rhi_backend "null")
endif()
set(MOSAIC_RHI_BACKEND "${_mosaic_default_rhi_backend}" CACHE STRING
  "Graphics RHI backend: vulkan or null")
set_property(CACHE MOSAIC_RHI_BACKEND PROPERTY STRINGS vulkan null)

# Linkage model.
set(MOSAIC_LINK_MODE "STATIC" CACHE STRING "Mosaic module linkage: STATIC or SHARED")
set_property(CACHE MOSAIC_LINK_MODE PROPERTY STRINGS STATIC SHARED)

# Sanitizer selection.
set(MOSAIC_SANITIZE "" CACHE STRING
  "Sanitizer preset: empty, address, undefined, address,undefined, or thread")
set_property(CACHE MOSAIC_SANITIZE PROPERTY STRINGS "" address undefined "address,undefined" thread)

# Validate option values and true module DAG dependencies.
if(NOT MOSAIC_LINK_MODE STREQUAL "STATIC" AND NOT MOSAIC_LINK_MODE STREQUAL "SHARED")
  message(FATAL_ERROR "MOSAIC_LINK_MODE must be STATIC or SHARED (got '${MOSAIC_LINK_MODE}').")
endif()

if(MOSAIC_SANITIZE AND NOT MOSAIC_SANITIZE MATCHES "^(address|undefined|address,undefined|thread)$")
  message(FATAL_ERROR
    "Unsupported MOSAIC_SANITIZE='${MOSAIC_SANITIZE}'. "
    "Expected one of: address, undefined, address,undefined, thread.")
endif()

if(NOT MOSAIC_ENABLE_RHI)
  set(MOSAIC_RHI_BACKEND "null")
  if(MOSAIC_ENABLE_GFX)
    message(FATAL_ERROR "MOSAIC_ENABLE_GFX=ON requires MOSAIC_ENABLE_RHI=ON.")
  endif()
endif()

if((MOSAIC_ENABLE_GFX_2D OR MOSAIC_ENABLE_GFX_3D OR MOSAIC_ENABLE_UI) AND NOT MOSAIC_ENABLE_ECS)
  message(FATAL_ERROR "MOSAIC_ENABLE_GFX_2D/GFX_3D/UI=ON requires MOSAIC_ENABLE_ECS=ON.")
endif()
if(MOSAIC_ENABLE_GFX_2D AND NOT MOSAIC_ENABLE_UI)
  message(FATAL_ERROR "MOSAIC_ENABLE_GFX_2D=ON requires MOSAIC_ENABLE_UI=ON.")
endif()

if(NOT MOSAIC_RHI_BACKEND MATCHES "^(vulkan|null)$")
  message(FATAL_ERROR
    "Unknown MOSAIC_RHI_BACKEND='${MOSAIC_RHI_BACKEND}'. Expected one of: vulkan, null.")
endif()

if(NOT MOSAIC_ENABLE_GFX)
  set(MOSAIC_ENABLE_GFX_2D OFF)
  set(MOSAIC_ENABLE_GFX_3D OFF)
  set(MOSAIC_ENABLE_ANIM_GFX OFF)
endif()

if(NOT MOSAIC_ENABLE_GFX_3D)
  set(MOSAIC_ENABLE_ANIM_GFX OFF)
endif()
if(MOSAIC_ENABLE_ANIM_GFX AND NOT MOSAIC_ENABLE_ANIMATION)
  message(FATAL_ERROR
    "MOSAIC_ENABLE_ANIM_GFX=ON requires both MOSAIC_ENABLE_ANIMATION=ON and MOSAIC_ENABLE_GFX_3D=ON.")
endif()

if(MOSAIC_ENABLE_SCENE AND NOT MOSAIC_ENABLE_ECS)
  message(FATAL_ERROR "MOSAIC_ENABLE_SCENE=ON requires MOSAIC_ENABLE_ECS=ON.")
endif()

if(MOSAIC_ENABLE_PHYSICS AND NOT MOSAIC_ENABLE_ECS)
  message(FATAL_ERROR "MOSAIC_ENABLE_PHYSICS=ON requires MOSAIC_ENABLE_ECS=ON.")
endif()

if(MOSAIC_ENABLE_AUDIO AND NOT MOSAIC_ENABLE_ECS)
  message(FATAL_ERROR "MOSAIC_ENABLE_AUDIO=ON requires MOSAIC_ENABLE_ECS=ON.")
endif()

if(MOSAIC_ENABLE_ANIMATION AND NOT MOSAIC_ENABLE_ECS)
  message(FATAL_ERROR "MOSAIC_ENABLE_ANIMATION=ON requires MOSAIC_ENABLE_ECS=ON.")
endif()

if(MOSAIC_ENABLE_AI AND NOT MOSAIC_ENABLE_ECS)
  message(FATAL_ERROR "MOSAIC_ENABLE_AI=ON requires MOSAIC_ENABLE_ECS=ON.")
endif()

# Normalized internal booleans.
if(MOSAIC_LINK_MODE STREQUAL "SHARED")
  set(MOSAIC_SHARED_LIBS ON)
else()
  set(MOSAIC_SHARED_LIBS OFF)
endif()

if(MOSAIC_ENABLE_RHI AND MOSAIC_RHI_BACKEND STREQUAL "vulkan")
  set(MOSAIC_RHI_IS_VULKAN ON)
  set(MOSAIC_RHI_IS_NULL OFF)
else()
  set(MOSAIC_RHI_IS_VULKAN OFF)
  set(MOSAIC_RHI_IS_NULL ON)
endif()

# Dynamic Vulkan loader (volk + VK_NO_PROTOTYPES): avoids linking MSVC vulkan-1.lib on LLVM-MinGW.
set(_mosaic_default_use_volk OFF)
if(MOSAIC_RHI_IS_VULKAN AND (MINGW OR WIN32 OR EXISTS "${PROJECT_SOURCE_DIR}/engine/vendor/volk/volk.h"))
  set(_mosaic_default_use_volk ON)
endif()
option(MOSAIC_USE_VOLK
  "Load Vulkan entry points dynamically via volk + VK_NO_PROTOTYPES (recommended on LLVM-MinGW/Windows)"
  ${_mosaic_default_use_volk})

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
  message(STATUS "  RHI / Shaders   : ${MOSAIC_RHI_BACKEND} (volk=${MOSAIC_USE_VOLK}) / slang")
  message(STATUS "  Spine + Core    : ecs=${MOSAIC_ENABLE_ECS} scene=${MOSAIC_ENABLE_SCENE} input=${MOSAIC_ENABLE_INPUT} stats=${MOSAIC_ENABLE_STATS}")
  message(STATUS "  Graphics        : rhi=${MOSAIC_ENABLE_RHI} gfx=${MOSAIC_ENABLE_GFX} 2d=${MOSAIC_ENABLE_GFX_2D} 3d=${MOSAIC_ENABLE_GFX_3D} anim_gfx=${MOSAIC_ENABLE_ANIM_GFX}")
  message(STATUS "  Optional        : ui=${MOSAIC_ENABLE_UI} physics=${MOSAIC_ENABLE_PHYSICS} audio=${MOSAIC_ENABLE_AUDIO} anim=${MOSAIC_ENABLE_ANIMATION} ai=${MOSAIC_ENABLE_AI}")
  message(STATUS "  Flags / Targets : det_fp=${MOSAIC_DETERMINISTIC_FP} sanitize=${MOSAIC_SANITIZE} tools=${MOSAIC_BUILD_TOOLS} tests=${MOSAIC_BUILD_TESTS}")
  message(STATUS "  Enabled modules : ${_enabled_mods}")
  message(STATUS "=====================================")
endfunction()
