include(deps/Vulkan)

list(APPEND MOSAIC_RHI_SRCS
  vulkan/vk_mem_alloc.cpp
  vulkan/vk_rhi_commands.cpp
  vulkan/vk_rhi_device.cpp
  vulkan/vk_rhi_pipeline.cpp
  vulkan/vk_rhi_resources.cpp
  vulkan/vk_rhi_wsi.cpp
  vulkan/vk_type_conv.cpp
)
list(APPEND MOSAIC_RHI_PRIV_DEPS
  $<BUILD_INTERFACE:mosaic::vulkan_loader> $<BUILD_INTERFACE:vendor::vma>)
if(WIN32)
  list(APPEND MOSAIC_RHI_PRIV_DEPS dwmapi)
endif()

if(MOSAIC_USE_VOLK)
  # volk loads the entry points, so LLVM-MinGW does not link the MSVC vulkan-1.lib.
  list(APPEND MOSAIC_RHI_DEFS
    VMA_STATIC_VULKAN_FUNCTIONS=0
    VMA_DYNAMIC_VULKAN_FUNCTIONS=1
  )
  if(NOT MOSAIC_SHARED_LIBS)
    list(APPEND MOSAIC_RHI_PRIV_DEPS $<INSTALL_INTERFACE:vendor_volk>)
  endif()
elseif(NOT MOSAIC_SHARED_LIBS)
  list(APPEND MOSAIC_RHI_PRIV_DEPS $<INSTALL_INTERFACE:Vulkan::Vulkan>)
  set(MOSAIC_RHI_SDK_PACKAGE Vulkan)
  set(MOSAIC_RHI_SDK_TARGET Vulkan::Vulkan)
endif()
