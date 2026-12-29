include_guard(GLOBAL)

if(NOT MOSAIC_ENABLE_RHI OR NOT MOSAIC_RHI_IS_VULKAN)
  return()
endif()

# Expose a unified mosaic::vulkan_loader target that isolates Vulkan SDK / volk
# discovery and keeps VK_NO_PROTOTYPES strictly private to mosaic_rhi.
if(TARGET mosaic::vulkan_loader)
  return()
endif()

add_library(mosaic::vulkan_loader INTERFACE IMPORTED GLOBAL)
set(MOSAIC_VULKAN_USE_VOLK OFF)
set(MOSAIC_VULKAN_NO_PROTOTYPES OFF)

# The first headers with VK_KHR_swapchain_maintenance1. An older loader library is fine.
set(_mosaic_vulkan_version 1.4.321)
string(CONCAT _mosaic_vulkan_missing
  "Vulkan ${_mosaic_vulkan_version} or newer not found (required when MOSAIC_ENABLE_RHI=ON and MOSAIC_RHI_BACKEND=vulkan). "
  "Install a newer Vulkan SDK, set VULKAN_SDK and configure again with --fresh, or configure a headless build "
  "with -DMOSAIC_ENABLE_GFX=OFF -DMOSAIC_RHI_BACKEND=null.")

# LLVM-MinGW does not find the MSVC vulkan-1.lib. The headers are known even then.
find_package(Vulkan QUIET GLOBAL)
if(NOT Vulkan_INCLUDE_DIRS OR Vulkan_VERSION VERSION_LESS _mosaic_vulkan_version)
  message(FATAL_ERROR "${_mosaic_vulkan_missing}")
endif()

if(MOSAIC_USE_VOLK)
  if(NOT TARGET Vulkan::Headers)
    add_library(Vulkan::Headers INTERFACE IMPORTED GLOBAL)
    set_target_properties(Vulkan::Headers PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${Vulkan_INCLUDE_DIRS}")
  endif()

  set(MOSAIC_VOLK_VERSION "1.4.304")
  set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
  set(VOLK_INSTALL OFF CACHE BOOL "" FORCE)
  include(FetchContent)
  if(FETCHCONTENT_BASE_DIR)
    set(_mosaic_deps_dir "${FETCHCONTENT_BASE_DIR}")
  else()
    set(_mosaic_deps_dir "${CMAKE_BINARY_DIR}/_deps")
  endif()
  message(STATUS "volk (${MOSAIC_VOLK_VERSION}): configuring dynamic Vulkan loader via FetchContent into ${_mosaic_deps_dir}/")
  FetchContent_Declare(
    volk
    URL            "https://github.com/zeux/volk/archive/refs/tags/${MOSAIC_VOLK_VERSION}.tar.gz"
    URL_HASH       SHA256=ab3d4a8ccaeb32652259cdd008399504a41792675b0421d90b67729ee274746f
    SOURCE_DIR     "${_mosaic_deps_dir}/volk-src"
    BINARY_DIR     "${CMAKE_BINARY_DIR}/_deps/volk-build"
  )
  FetchContent_MakeAvailable(volk)
  if(TARGET volk)
    set_target_properties(volk PROPERTIES EXCLUDE_FROM_ALL TRUE)
  endif()

  add_library(vendor_volk STATIC "${volk_SOURCE_DIR}/volk.c")
  add_library(vendor::volk ALIAS vendor_volk)
  target_include_directories(vendor_volk SYSTEM PUBLIC "$<BUILD_INTERFACE:${volk_SOURCE_DIR}>")
  target_link_libraries(vendor_volk PUBLIC $<BUILD_INTERFACE:Vulkan::Headers>)
  target_compile_definitions(vendor_volk PUBLIC VK_NO_PROTOTYPES)
  if(WIN32)
    target_compile_definitions(vendor_volk PRIVATE VK_USE_PLATFORM_WIN32_KHR)
  elseif(APPLE)
    target_compile_definitions(vendor_volk PUBLIC VK_USE_PLATFORM_METAL_EXT)
  elseif(UNIX)
    target_link_libraries(vendor_volk PRIVATE ${CMAKE_DL_LIBS})
  endif()
  mosaic_apply_vendor_opt(vendor_volk)
  set_target_properties(vendor_volk PROPERTIES POSITION_INDEPENDENT_CODE ON)
  if(NOT MOSAIC_SHARED_LIBS)
    install(TARGETS vendor_volk EXPORT MosaicTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  endif()

  set_target_properties(mosaic::vulkan_loader PROPERTIES
    INTERFACE_LINK_LIBRARIES "vendor::volk;Vulkan::Headers"
    INTERFACE_COMPILE_DEFINITIONS "VK_NO_PROTOTYPES;MOSAIC_VULKAN_USE_VOLK=1"
  )
  set(MOSAIC_VULKAN_USE_VOLK ON)
  set(MOSAIC_SDK_VOLK ON CACHE INTERNAL "Installed SDK uses volk" FORCE)
  set(MOSAIC_VULKAN_NO_PROTOTYPES ON)
  message(STATUS "Vulkan RHI: using volk + Vulkan::Headers with VK_NO_PROTOTYPES")
  return()
endif()

if(TARGET Vulkan::Vulkan)
  set_target_properties(mosaic::vulkan_loader PROPERTIES
    INTERFACE_LINK_LIBRARIES "Vulkan::Vulkan"
  )
  message(STATUS "Vulkan RHI: using Vulkan::Vulkan (MOSAIC_USE_VOLK=OFF).")
  return()
endif()

message(FATAL_ERROR "${_mosaic_vulkan_missing}")
