include_guard(GLOBAL)

if(NOT MOSAIC_ENABLE_AUDIO)
  return()
endif()

if(TARGET vendor::miniaudio)
  return()
endif()

add_library(vendor_miniaudio STATIC
  "${MOSAIC_ENGINE_ROOT}/src/audio/miniaudio_impl.cpp"
  "${MOSAIC_ENGINE_ROOT}/src/audio/stb_vorbis_impl.cpp")
add_library(vendor::miniaudio ALIAS vendor_miniaudio)
target_include_directories(vendor_miniaudio SYSTEM PUBLIC "$<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/vendor/miniaudio>")
target_include_directories(vendor_miniaudio SYSTEM PRIVATE "${MOSAIC_ENGINE_ROOT}/vendor/stb")
if(WIN32)
  target_link_libraries(vendor_miniaudio PRIVATE winmm)
elseif(UNIX AND NOT APPLE)
  target_link_libraries(vendor_miniaudio PRIVATE pthread m dl)
endif()
mosaic_apply_vendor_opt(vendor_miniaudio)
set_target_properties(vendor_miniaudio PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MOSAIC_SHARED_LIBS)
  install(TARGETS vendor_miniaudio EXPORT MosaicTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()
