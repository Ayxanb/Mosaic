# Mosaic SDK Engine Modules
# Always builds only the naked spine (base, platform, core, modules, assets, app).
# All optional domain modules and vendor dependencies load strictly on demand.

# Rank 0 header-only foundation modules (zero leaky umbrella target).
include(deps/HeaderOnly)

mosaic_add_header_module(math
  PUBLIC_DEPS vendor::glm
  COMPILE_DEFS
    GLM_ENABLE_EXPERIMENTAL
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_FORCE_RADIANS
    GLM_FORCE_QUAT_DATA_WXYZ
)

mosaic_add_header_module(spatial)

# Build-only JSON internals (bounded parser, JsonValue storage bridge) shared by
# engine sources and tools. Never installed or exported: consumers link it as
# PRIVATE $<BUILD_INTERFACE:mosaic_json_internal>.
add_library(mosaic_json_internal INTERFACE)
target_include_directories(mosaic_json_internal INTERFACE "${MOSAIC_ENGINE_ROOT}/src/internal")
target_link_libraries(mosaic_json_internal INTERFACE mosaic_build_config vendor::nlohmann)

# --- Naked Spine (always built) ---
add_subdirectory(src/base)
if(MOSAIC_ENABLE_GFX)
  include(deps/SDL3)
endif()
add_subdirectory(src/platform)

if(MOSAIC_ENABLE_TRACY)
  include(deps/Tracy)
endif()
add_subdirectory(src/core)

add_subdirectory(src/app)
add_subdirectory(src/modules)
add_subdirectory(src/assets)

# --- Optional Core / Simulation Modules ---
if(MOSAIC_ENABLE_ECS)
  add_subdirectory(src/ecs)
  add_subdirectory(src/serialize)
endif()

if(MOSAIC_ENABLE_STATS)
  add_subdirectory(src/stats)
endif()

if(MOSAIC_ENABLE_INPUT)
  add_subdirectory(src/input)
endif()

if(MOSAIC_ENABLE_SCENE)
  add_subdirectory(src/scene)
endif()

# --- Optional Graphics & RHI Modules ---
if(MOSAIC_ENABLE_RHI)
  if(MOSAIC_RHI_IS_VULKAN)
    include(deps/Vulkan)
  endif()
  add_subdirectory(src/rhi)
endif()

if(MOSAIC_ENABLE_ANIMATION)
  add_subdirectory(src/animation)
endif()

if(MOSAIC_ENABLE_GFX)
  add_subdirectory(src/gfx)
endif()

if(MOSAIC_ENABLE_GFX_3D AND TARGET mosaic::gfx)
  add_subdirectory(src/gfx_3d)
endif()

if(MOSAIC_ENABLE_GFX AND MOSAIC_ENABLE_ANIM_GFX)
  add_subdirectory(src/anim_gfx)
endif()

if(MOSAIC_ENABLE_UI)
  add_subdirectory(src/ui)
endif()

if(MOSAIC_ENABLE_GFX_2D AND TARGET mosaic::gfx AND TARGET mosaic::ui)
  add_subdirectory(src/gfx_2d)
endif()

# --- Optional Domain Modules (vendor deps loaded strictly on demand) ---
if(MOSAIC_ENABLE_PHYSICS)
  include(deps/Jolt)
  add_subdirectory(src/physics)
endif()

if(MOSAIC_ENABLE_AUDIO)
  include(deps/Miniaudio)
  add_subdirectory(src/audio)
endif()

if(MOSAIC_ENABLE_AI)
  include(deps/Recast)
  add_subdirectory(src/ai)
endif()

# Build-time runtime asset sync (no configure-time file copy).
if(IS_DIRECTORY "${MOSAIC_ENGINE_ROOT}/assets/locale")
  add_custom_target(mosaic_copy_assets ALL
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${PROJECT_BINARY_DIR}/bin/content/engine/assets/locale"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
      "${MOSAIC_ENGINE_ROOT}/assets/locale"
      "${PROJECT_BINARY_DIR}/bin/content/engine/assets/locale"
    COMMENT "Syncing Mosaic runtime assets"
    VERBATIM
  )
endif()
