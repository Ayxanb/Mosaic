include_guard(GLOBAL)

if(NOT MOSAIC_ENABLE_IMPORTERS)
  set(MOSAIC_SDK_BUNDLED_ASSIMP OFF CACHE INTERNAL "Mosaic SDK ships bundled Assimp archive" FORCE)
  set(MOSAIC_SDK_BUNDLED_ASSIMP_FILE "" CACHE INTERNAL "Bundled Assimp archive filename" FORCE)
  return()
endif()

if(TARGET vendor::assimp)
  return()
endif()

set(MOSAIC_ASSIMP_VERSION "v6.0.5")
set(_mosaic_assimp_lib_name "${CMAKE_STATIC_LIBRARY_PREFIX}assimp${CMAKE_STATIC_LIBRARY_SUFFIX}")
set(_mosaic_assimp_zlib_name "${CMAKE_STATIC_LIBRARY_PREFIX}zlib${CMAKE_STATIC_LIBRARY_SUFFIX}")
set(MOSAIC_ASSIMP_PREBUILT_LIB "${MOSAIC_ENGINE_ROOT}/vendor/assimp/lib/${_mosaic_assimp_lib_name}")
set(MOSAIC_ASSIMP_PREBUILT_ZLIB "${MOSAIC_ENGINE_ROOT}/vendor/assimp/lib/${_mosaic_assimp_zlib_name}")

# Fast path: reuse local prebuilt static libraries if already staged.
if(EXISTS "${MOSAIC_ASSIMP_PREBUILT_LIB}" AND EXISTS "${MOSAIC_ASSIMP_PREBUILT_ZLIB}")
  add_library(vendor_assimp INTERFACE)
  target_include_directories(vendor_assimp SYSTEM INTERFACE "$<BUILD_INTERFACE:${MOSAIC_ENGINE_ROOT}/vendor/assimp/include>")
  if(NOT MOSAIC_SHARED_LIBS)
    set(MOSAIC_SDK_BUNDLED_ASSIMP ON CACHE INTERNAL "Mosaic SDK ships bundled Assimp archive" FORCE)
    set(MOSAIC_SDK_BUNDLED_ASSIMP_FILE "${CMAKE_STATIC_LIBRARY_PREFIX}mosaic_assimp${CMAKE_STATIC_LIBRARY_SUFFIX}" CACHE INTERNAL "Bundled Assimp archive filename" FORCE)
    target_link_libraries(vendor_assimp INTERFACE "$<BUILD_INTERFACE:${MOSAIC_ASSIMP_PREBUILT_LIB}>" "$<INSTALL_INTERFACE:mosaic::bundled_assimp>" vendor::zlib)
    install(FILES "${MOSAIC_ASSIMP_PREBUILT_LIB}"
      DESTINATION "${CMAKE_INSTALL_LIBDIR}"
      RENAME "${MOSAIC_SDK_BUNDLED_ASSIMP_FILE}"
    )
    install(TARGETS vendor_assimp EXPORT MosaicTargets)
  else()
    set(MOSAIC_SDK_BUNDLED_ASSIMP OFF CACHE INTERNAL "Mosaic SDK ships bundled Assimp archive" FORCE)
    set(MOSAIC_SDK_BUNDLED_ASSIMP_FILE "" CACHE INTERNAL "Bundled Assimp archive filename" FORCE)
    target_link_libraries(vendor_assimp INTERFACE "$<BUILD_INTERFACE:${MOSAIC_ASSIMP_PREBUILT_LIB}>" vendor::zlib)
  endif()
  add_library(vendor::assimp ALIAS vendor_assimp)
  message(STATUS "Assimp (${MOSAIC_ASSIMP_VERSION}): using staged prebuilt libraries in engine/vendor/assimp/lib/")
else()
  # Automatic fallback: fetch and build Assimp cleanly via FetchContent into _deps/.
  include(FetchContent)
  if(NOT FETCHCONTENT_BASE_DIR)
    set(FETCHCONTENT_BASE_DIR "${CMAKE_BINARY_DIR}/_deps" CACHE PATH "FetchContent cache directory")
  endif()

  set(CMAKE_DEBUG_POSTFIX "" CACHE STRING "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
  set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
  set(ASSIMP_INSTALL_PDB OFF CACHE BOOL "" FORCE)
  if(TARGET zlibstatic OR TARGET ZLIB::ZLIB)
    set(ASSIMP_BUILD_ZLIB OFF CACHE BOOL "" FORCE)
  else()
    set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
  endif()
  set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
  set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)

  message(STATUS "Assimp (${MOSAIC_ASSIMP_VERSION}): prebuilt libs absent, configuring via FetchContent into ${FETCHCONTENT_BASE_DIR}/")
  FetchContent_Declare(
    assimp
    GIT_REPOSITORY https://github.com/assimp/assimp.git
    GIT_TAG        ${MOSAIC_ASSIMP_VERSION}
    GIT_SHALLOW    TRUE
  )
  # Assimp assumes a pre-set ZLIB_FOUND denotes two bundled build targets.
  if(NOT TARGET zlibstatic)
    unset(ZLIB_FOUND)
  endif()
  FetchContent_MakeAvailable(assimp)
  set(CMAKE_DEBUG_POSTFIX "" CACHE STRING "" FORCE)

  if(TARGET assimp)
    mosaic_apply_vendor_opt(assimp)
    set_target_properties(assimp PROPERTIES POSITION_INDEPENDENT_CODE ON)
    # Strip MinGW's unclosed static linker flags that break downstream targets.
    get_target_property(_assimp_iface assimp INTERFACE_LINK_LIBRARIES)
    if(_assimp_iface)
      list(REMOVE_ITEM _assimp_iface "-static-libgcc" "-static-libstdc++" "-Wl,-Bstatic" "-lstdc++" "-lwinpthread")
      set_target_properties(assimp PROPERTIES INTERFACE_LINK_LIBRARIES "${_assimp_iface}")
    endif()
  endif()

  add_library(vendor_assimp INTERFACE)
  if(NOT MOSAIC_SHARED_LIBS)
    set(MOSAIC_SDK_BUNDLED_ASSIMP ON CACHE INTERNAL "Mosaic SDK ships bundled Assimp archive" FORCE)
    set(MOSAIC_SDK_BUNDLED_ASSIMP_FILE "${CMAKE_STATIC_LIBRARY_PREFIX}mosaic_assimp${CMAKE_STATIC_LIBRARY_SUFFIX}" CACHE INTERNAL "Bundled Assimp archive filename" FORCE)
    target_link_libraries(vendor_assimp INTERFACE $<BUILD_INTERFACE:assimp::assimp> $<INSTALL_INTERFACE:mosaic::bundled_assimp> vendor::zlib)
    install(FILES "$<TARGET_FILE:assimp>"
      DESTINATION "${CMAKE_INSTALL_LIBDIR}"
      RENAME "${MOSAIC_SDK_BUNDLED_ASSIMP_FILE}"
    )
    install(TARGETS vendor_assimp EXPORT MosaicTargets)
  else()
    set(MOSAIC_SDK_BUNDLED_ASSIMP OFF CACHE INTERNAL "Mosaic SDK ships bundled Assimp archive" FORCE)
    set(MOSAIC_SDK_BUNDLED_ASSIMP_FILE "" CACHE INTERNAL "Bundled Assimp archive filename" FORCE)
    target_link_libraries(vendor_assimp INTERFACE $<BUILD_INTERFACE:assimp::assimp> vendor::zlib)
  endif()
  add_library(vendor::assimp ALIAS vendor_assimp)
endif()
