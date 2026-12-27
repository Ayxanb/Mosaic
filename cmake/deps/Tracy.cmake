include_guard(GLOBAL)

if(NOT MOSAIC_ENABLE_TRACY)
  return()
endif()

if(TARGET vendor::tracy)
  return()
endif()

add_library(vendor_tracy STATIC "${MOSAIC_ENGINE_ROOT}/vendor/tracy/public/TracyClient.cpp")
add_library(vendor::tracy ALIAS vendor_tracy)
target_include_directories(vendor_tracy SYSTEM INTERFACE "$<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/vendor/tracy/public>")
target_compile_definitions(vendor_tracy PUBLIC TRACY_ENABLE TRACY_ON_DEMAND)
set_target_properties(vendor_tracy PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(WIN32)
  target_link_libraries(vendor_tracy PUBLIC ws2_32 advapi32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(vendor_tracy PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()
mosaic_apply_vendor_opt(vendor_tracy)
if(MSVC)
  target_compile_options(vendor_tracy PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:/EHs-c->
    $<$<COMPILE_LANGUAGE:CXX>:/GR->
  )
  target_compile_definitions(vendor_tracy PRIVATE _HAS_EXCEPTIONS=0)
else()
  target_compile_options(vendor_tracy PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
  )
endif()
install(TARGETS vendor_tracy EXPORT MosaicTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
