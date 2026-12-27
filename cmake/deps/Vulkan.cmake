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

# Always try Vulkan Headers first so LLVM-MinGW builds do not require MSVC vulkan-1.lib.
find_package(Vulkan 1.4 QUIET COMPONENTS Headers GLOBAL)
if(NOT TARGET Vulkan::Headers)
  find_package(Vulkan 1.4 QUIET GLOBAL)
endif()

set(_mosaic_vulkan_headers_target "")
if(TARGET Vulkan::Headers)
  set(_mosaic_vulkan_headers_target Vulkan::Headers)
elseif(Vulkan_INCLUDE_DIRS)
  if(NOT TARGET mosaic::vulkan_headers_only)
    add_library(mosaic::vulkan_headers_only INTERFACE IMPORTED GLOBAL)
    set_target_properties(mosaic::vulkan_headers_only PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${Vulkan_INCLUDE_DIRS}"
    )
  endif()
  set(_mosaic_vulkan_headers_target mosaic::vulkan_headers_only)
endif()

if(MOSAIC_USE_VOLK)
  set(_mosaic_volk_target "")
  set(_mosaic_volk_dir "${MOSAIC_ENGINE_ROOT}/vendor/volk")

  if(EXISTS "${_mosaic_volk_dir}/volk.c" AND EXISTS "${_mosaic_volk_dir}/volk.h")
    set(_mosaic_volk_src_dir "${_mosaic_volk_dir}")
  else()
    find_package(volk QUIET CONFIG)
    if(TARGET volk::volk)
      set(_mosaic_volk_target volk::volk)
    else()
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
        GIT_REPOSITORY https://github.com/zeux/volk.git
        GIT_TAG        ${MOSAIC_VOLK_VERSION}
        GIT_SHALLOW    TRUE
        SOURCE_DIR     "${_mosaic_deps_dir}/volk-src"
        BINARY_DIR     "${CMAKE_BINARY_DIR}/_deps/volk-build"
      )
      FetchContent_MakeAvailable(volk)
      if(TARGET volk)
        set_target_properties(volk PROPERTIES EXCLUDE_FROM_ALL TRUE)
      endif()
      set(_mosaic_volk_src_dir "${volk_SOURCE_DIR}")
    endif()
  endif()

  if(NOT _mosaic_volk_target AND DEFINED _mosaic_volk_src_dir AND EXISTS "${_mosaic_volk_src_dir}/volk.c")
    if(NOT _mosaic_vulkan_headers_target)
      message(FATAL_ERROR
        "Vulkan 1.4 SDK headers not found (required when MOSAIC_ENABLE_RHI=ON and MOSAIC_RHI_BACKEND=vulkan). "
        "Install the Vulkan 1.4 SDK and ensure VULKAN_SDK is set, or configure a headless build "
        "with -DMOSAIC_ENABLE_GFX=OFF -DMOSAIC_RHI_BACKEND=null.")
    endif()
    add_library(vendor_volk STATIC "${_mosaic_volk_src_dir}/volk.c")
    add_library(vendor::volk ALIAS vendor_volk)
    target_include_directories(vendor_volk SYSTEM PUBLIC "$<BUILD_INTERFACE:${_mosaic_volk_src_dir}>")
    target_link_libraries(vendor_volk PUBLIC $<BUILD_INTERFACE:${_mosaic_vulkan_headers_target}>)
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
    set(_mosaic_volk_target vendor::volk)
  endif()

  if(_mosaic_volk_target AND _mosaic_vulkan_headers_target)
    set_target_properties(mosaic::vulkan_loader PROPERTIES
      INTERFACE_LINK_LIBRARIES "${_mosaic_volk_target};${_mosaic_vulkan_headers_target}"
      INTERFACE_COMPILE_DEFINITIONS "VK_NO_PROTOTYPES;MOSAIC_VULKAN_USE_VOLK=1"
    )
    set(MOSAIC_VULKAN_USE_VOLK ON)
    set(MOSAIC_SDK_VOLK ON CACHE INTERNAL "Installed SDK uses volk" FORCE)
    if(NOT TARGET vendor_volk)
      set(MOSAIC_SDK_SYSTEM_VOLK ON CACHE INTERNAL "SDK needs external volk" FORCE)
    endif()
    set(MOSAIC_VULKAN_NO_PROTOTYPES ON)
    message(STATUS "Vulkan RHI: using volk (${_mosaic_volk_target}) + ${_mosaic_vulkan_headers_target} with VK_NO_PROTOTYPES")
    return()
  endif()
endif()

if(NOT TARGET Vulkan::Vulkan)
  find_package(Vulkan 1.4 QUIET GLOBAL)
endif()

if(TARGET Vulkan::Vulkan)
  set_target_properties(mosaic::vulkan_loader PROPERTIES
    INTERFACE_LINK_LIBRARIES "Vulkan::Vulkan"
  )
  message(STATUS "Vulkan RHI: using Vulkan::Vulkan (MOSAIC_USE_VOLK=OFF).")
  return()
endif()

message(FATAL_ERROR
  "Vulkan 1.4 SDK not found (required when MOSAIC_ENABLE_RHI=ON and MOSAIC_RHI_BACKEND=vulkan). "
  "Install the Vulkan 1.4 SDK and ensure VULKAN_SDK is set, or configure a headless build "
  "with -DMOSAIC_ENABLE_GFX=OFF -DMOSAIC_RHI_BACKEND=null.")
