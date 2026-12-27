include_guard(GLOBAL)

option(MOSAIC_JOLT_DETERMINISTIC "Enable JPH_CROSS_PLATFORM_DETERMINISTIC" OFF)
option(MOSAIC_JOLT_DOUBLE_PRECISION "Enable JPH_DOUBLE_PRECISION" OFF)

if(NOT MOSAIC_ENABLE_PHYSICS)
  return()
endif()

if(TARGET vendor::jolt)
  return()
endif()

add_library(vendor_jolt STATIC "${MOSAIC_ENGINE_ROOT}/src/physics/jolt_impl.cpp")
add_library(vendor::jolt ALIAS vendor_jolt)
target_include_directories(vendor_jolt SYSTEM PUBLIC "$<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/vendor/JoltPhysics>")
target_compile_definitions(vendor_jolt PUBLIC JPH_NO_DEBUG)
if(MOSAIC_DETERMINISTIC_FP OR MOSAIC_JOLT_DETERMINISTIC)
  target_compile_definitions(vendor_jolt PUBLIC JPH_CROSS_PLATFORM_DETERMINISTIC)
  if(MSVC)
    target_compile_options(vendor_jolt PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/fp:precise>)
  else()
    target_compile_options(vendor_jolt PRIVATE
      $<$<COMPILE_LANGUAGE:CXX>:-fno-fast-math>
      $<$<COMPILE_LANGUAGE:CXX>:-ffp-contract=off>
      $<$<COMPILE_LANGUAGE:CXX>:-frounding-math>
    )
  endif()
endif()
if(MOSAIC_JOLT_DOUBLE_PRECISION)
  target_compile_definitions(vendor_jolt PUBLIC JPH_DOUBLE_PRECISION)
endif()
mosaic_apply_vendor_opt(vendor_jolt)
if(MSVC)
  target_compile_options(vendor_jolt PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:/EHs-c->
    $<$<COMPILE_LANGUAGE:CXX>:/GR->
  )
  target_compile_definitions(vendor_jolt PRIVATE _HAS_EXCEPTIONS=0)
else()
  target_compile_options(vendor_jolt PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
  )
endif()
set_target_properties(vendor_jolt PROPERTIES
  CXX_STANDARD 17
  POSITION_INDEPENDENT_CODE ON
)
if(NOT MOSAIC_SHARED_LIBS)
  install(TARGETS vendor_jolt EXPORT MosaicTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()
