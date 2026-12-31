if(MOSAIC_ENABLE_TRACY)
  include(deps/Tracy)
endif()

set(MOSAIC_CORE_PRIV_DEPS $<BUILD_INTERFACE:mosaic_json_internal>)
set(MOSAIC_CORE_SIMD_SRCS)
set(core_simd_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
  set(core_simd_arch "${CMAKE_OSX_ARCHITECTURES}")
endif()
string(TOLOWER "${core_simd_arch}" core_simd_arch)
if(core_simd_arch MATCHES "^(x86_64|amd64|x64)$")
  list(APPEND MOSAIC_CORE_SIMD_SRCS simd_avx2.cpp)
  set(core_simd_avx2 1)
  if(MSVC)
    set_property(SOURCE simd_avx2.cpp APPEND PROPERTY COMPILE_OPTIONS /arch:AVX2 /fp:strict)
  else()
    set_property(SOURCE simd_avx2.cpp APPEND PROPERTY COMPILE_OPTIONS -mavx2 -ffp-contract=off)
  endif()
elseif(core_simd_arch MATCHES "^(aarch64|arm64)$")
  list(APPEND MOSAIC_CORE_SIMD_SRCS simd_neon.cpp)
  set(core_simd_neon 1)
  if(MSVC)
    set_property(SOURCE simd_neon.cpp APPEND PROPERTY COMPILE_OPTIONS /fp:strict)
  else()
    set_property(SOURCE simd_neon.cpp APPEND PROPERTY COMPILE_OPTIONS -ffp-contract=off)
  endif()
endif()

if(WIN32)
  list(APPEND MOSAIC_CORE_PRIV_DEPS dbghelp shell32)
endif()

mosaic_add_module(
  NAME core
  SOURCES
    allocator.cpp
    crash_reporter.cpp
    cvar.cpp
    frame_allocator.cpp
    jobsystem.cpp
    json.cpp
    json_reflect.cpp
    module_id.cpp
    simd.cpp
    vm_arena.cpp
    ${MOSAIC_CORE_SIMD_SRCS}
  PUBLIC_DEPS mosaic::base mosaic::platform mosaic::math
  PRIVATE_DEPS ${MOSAIC_CORE_PRIV_DEPS}
)

if(MOSAIC_ENABLE_TRACY)
  target_sources(mosaic_core PRIVATE profiler.cpp)
  target_link_libraries(mosaic_core PRIVATE vendor::tracy)
  target_compile_definitions(mosaic_core PUBLIC TRACY_ENABLE TRACY_ON_DEMAND)
endif()
# The SIMD sources add target and floating-point flags that the PCH is not built with.
set_property(SOURCE simd.cpp ${MOSAIC_CORE_SIMD_SRCS} PROPERTY SKIP_PRECOMPILE_HEADERS ON)
target_compile_definitions(mosaic_core PRIVATE
  MOSAIC_SIMD_AVX2=$<BOOL:${core_simd_avx2}>
  MOSAIC_SIMD_NEON=$<BOOL:${core_simd_neon}>
)
if(MSVC)
  set_property(SOURCE simd.cpp APPEND PROPERTY COMPILE_OPTIONS /fp:strict)
else()
  set_property(SOURCE simd.cpp APPEND PROPERTY COMPILE_OPTIONS -ffp-contract=off)
endif()
