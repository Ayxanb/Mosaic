set(MOSAIC_RHI_SRCS
  format_info.cpp
  renderdoc_hook.cpp
  rhi_device.cpp
  rhi_encoder.cpp
)
set(MOSAIC_RHI_PRIV_DEPS "")

if(MOSAIC_RHI_IS_VULKAN)
  list(APPEND MOSAIC_RHI_SRCS
    vulkan/vk_mem_alloc.cpp
    vulkan/vk_rhi_commands.cpp
    vulkan/vk_rhi_device.cpp
    vulkan/vk_rhi_pipeline.cpp
    vulkan/vk_rhi_resources.cpp
    vulkan/vk_rhi_wsi.cpp
    vulkan/vk_type_conv.cpp
  )
  if(TARGET mosaic::vulkan_loader)
    list(APPEND MOSAIC_RHI_PRIV_DEPS $<BUILD_INTERFACE:mosaic::vulkan_loader>
         $<BUILD_INTERFACE:vendor::vma>)
    if(MOSAIC_VULKAN_USE_VOLK AND TARGET vendor_volk)
      if(NOT MOSAIC_SHARED_LIBS)
        list(APPEND MOSAIC_RHI_PRIV_DEPS $<INSTALL_INTERFACE:vendor_volk>)
      endif()
    elseif(MOSAIC_VULKAN_USE_VOLK)
      if(NOT MOSAIC_SHARED_LIBS)
        list(APPEND MOSAIC_RHI_PRIV_DEPS $<INSTALL_INTERFACE:volk::volk>)
      endif()
    else()
      if(NOT MOSAIC_SHARED_LIBS)
        list(APPEND MOSAIC_RHI_PRIV_DEPS $<INSTALL_INTERFACE:Vulkan::Vulkan>)
      endif()
    endif()
  else()
    if(MOSAIC_SHARED_LIBS)
      list(APPEND MOSAIC_RHI_PRIV_DEPS $<BUILD_INTERFACE:Vulkan::Vulkan> $<BUILD_INTERFACE:vendor::vma>)
    else()
      list(APPEND MOSAIC_RHI_PRIV_DEPS Vulkan::Vulkan $<BUILD_INTERFACE:vendor::vma>)
    endif()
  endif()
  if(WIN32)
    list(APPEND MOSAIC_RHI_PRIV_DEPS dwmapi)
  endif()
elseif(MOSAIC_RHI_IS_NULL)
  list(APPEND MOSAIC_RHI_SRCS
    null/null_rhi.cpp
  )
endif()

mosaic_add_module(
  NAME rhi
  SOURCES ${MOSAIC_RHI_SRCS}
  PUBLIC_HEADERS
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/rhi/renderdoc_hook.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/rhi/rhi_contract.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/rhi/rhi_device.hpp"
    "${MOSAIC_ENGINE_ROOT}/include/mosaic/rhi/types.hpp"
  PUBLIC_DEPS mosaic::base mosaic::platform
  PRIVATE_DEPS ${MOSAIC_RHI_PRIV_DEPS}
  INTERNAL_SRC_ACCESS
)

if(MOSAIC_RHI_IS_VULKAN AND MOSAIC_VULKAN_NO_PROTOTYPES)
  # VK_NO_PROTOTYPES disables static Vulkan function prototypes in <vulkan/vulkan.h>
  # so LLVM-MinGW builds can load entry points dynamically (via volk or vkGetInstanceProcAddr)
  # without linking MSVC vulkan-1.lib. Keep PRIVATE so Vulkan macros never cross the SDK header firewall.
  target_compile_definitions(mosaic_rhi PRIVATE
    VK_NO_PROTOTYPES
    VMA_STATIC_VULKAN_FUNCTIONS=0
    VMA_DYNAMIC_VULKAN_FUNCTIONS=1
  )
  if(MOSAIC_VULKAN_USE_VOLK)
    target_compile_definitions(mosaic_rhi PRIVATE MOSAIC_VULKAN_USE_VOLK=1)
  endif()
endif()
