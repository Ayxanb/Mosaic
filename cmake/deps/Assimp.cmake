include_guard(GLOBAL)

if(NOT MOSAIC_ENABLE_IMPORTERS)
  set(MOSAIC_SDK_BUNDLED_ASSIMP OFF CACHE INTERNAL "Mosaic SDK ships bundled Assimp archive" FORCE)
  set(MOSAIC_SDK_BUNDLED_ASSIMP_FILE "" CACHE INTERNAL "Bundled Assimp archive filename" FORCE)
  return()
endif()

if(TARGET vendor::assimp)
  return()
endif()

set(MOSAIC_ASSIMP_VERSION "6.0.6")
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

message(STATUS "Assimp (${MOSAIC_ASSIMP_VERSION}): configuring static library via FetchContent into ${FETCHCONTENT_BASE_DIR}/")
FetchContent_Declare(
  assimp
  URL            "https://github.com/assimp/assimp/archive/refs/tags/v${MOSAIC_ASSIMP_VERSION}.tar.gz"
  URL_HASH       SHA256=5f7ed412b76575621df0525a762b31da5874afff352b3a890c6308db4ac7204c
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
