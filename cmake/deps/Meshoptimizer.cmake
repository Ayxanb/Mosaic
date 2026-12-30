include_guard(GLOBAL)

if(TARGET vendor::meshoptimizer)
  return()
endif()

# meshoptimizer v1.3 (github.com/zeux/meshoptimizer, MIT). Only the sources of simplification and of
# the vertex cache, overdraw and vertex fetch optimizers are vendored; the header declares the rest.
add_library(vendor_meshoptimizer STATIC
  "${MOSAIC_ENGINE_ROOT}/vendor/meshoptimizer/src/allocator.cpp"
  "${MOSAIC_ENGINE_ROOT}/vendor/meshoptimizer/src/overdrawoptimizer.cpp"
  "${MOSAIC_ENGINE_ROOT}/vendor/meshoptimizer/src/simplifier.cpp"
  "${MOSAIC_ENGINE_ROOT}/vendor/meshoptimizer/src/vcacheoptimizer.cpp"
  "${MOSAIC_ENGINE_ROOT}/vendor/meshoptimizer/src/vfetchoptimizer.cpp")
add_library(vendor::meshoptimizer ALIAS vendor_meshoptimizer)
target_include_directories(vendor_meshoptimizer SYSTEM PUBLIC
  "$<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/vendor/meshoptimizer/src>")
mosaic_apply_vendor_opt(vendor_meshoptimizer)
if(MSVC)
  target_compile_options(vendor_meshoptimizer PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:/EHs-c->
    $<$<COMPILE_LANGUAGE:CXX>:/GR->
  )
  target_compile_definitions(vendor_meshoptimizer PRIVATE _HAS_EXCEPTIONS=0)
else()
  target_compile_options(vendor_meshoptimizer PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
  )
endif()
set_target_properties(vendor_meshoptimizer PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MOSAIC_SHARED_LIBS)
  install(TARGETS vendor_meshoptimizer EXPORT MosaicTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()
