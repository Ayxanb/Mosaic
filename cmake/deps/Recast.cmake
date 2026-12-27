include_guard(GLOBAL)

if(NOT MOSAIC_ENABLE_AI)
  return()
endif()

if(TARGET vendor::recast)
  return()
endif()

file(GLOB_RECURSE recast_sources CONFIGURE_DEPENDS
  "${MOSAIC_ENGINE_ROOT}/vendor/recast/Recast/Source/*.cpp"
  "${MOSAIC_ENGINE_ROOT}/vendor/recast/Detour/Source/*.cpp")
add_library(vendor_recast STATIC ${recast_sources})
add_library(vendor::recast ALIAS vendor_recast)
target_include_directories(vendor_recast SYSTEM PUBLIC
  "$<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/vendor/recast/Recast/Include>"
  "$<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/vendor/recast/Detour/Include>")
mosaic_apply_vendor_opt(vendor_recast)
if(MSVC)
  target_compile_options(vendor_recast PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:/EHs-c->
    $<$<COMPILE_LANGUAGE:CXX>:/GR->
  )
  target_compile_definitions(vendor_recast PRIVATE _HAS_EXCEPTIONS=0)
else()
  target_compile_options(vendor_recast PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
  )
endif()
set_target_properties(vendor_recast PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MOSAIC_SHARED_LIBS)
  install(TARGETS vendor_recast EXPORT MosaicTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()
