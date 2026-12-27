#ifndef MOSAIC_COMMON_MACROS_DEFINED
#define MOSAIC_COMMON_MACROS_DEFINED
/* Portable shader ABI attribute macros.
   Slang runs preprocessing once per compilation invocation without a built-in
   __spirv__ macro, so SlangShaders.cmake defines MOSAIC_TARGET_SPIRV,
   MOSAIC_TARGET_DXIL, or MOSAIC_TARGET_METAL via -D. Unspecified invocations
   default to SPIR-V to preserve the set=0, bindings 0..4 Vulkan ABI. */
#if defined(MOSAIC_TARGET_DXIL)
#define MOSAIC_VK_BINDING(b, s)
#define MOSAIC_VK_IMAGE_FORMAT(fmt)
#define MOSAIC_VK_LOCATION(loc)
#define MOSAIC_PUSH_CONSTANT
#define MOSAIC_PUSH_CONSTANT_REGISTER : register(b0, space0)
#define MOSAIC_DXIL_REGISTER(reg, sp) : register(reg, space##sp)
#elif defined(MOSAIC_TARGET_METAL)
#define MOSAIC_VK_BINDING(b, s)
#define MOSAIC_VK_IMAGE_FORMAT(fmt)
#define MOSAIC_VK_LOCATION(loc)
#define MOSAIC_PUSH_CONSTANT
#define MOSAIC_PUSH_CONSTANT_REGISTER
#define MOSAIC_DXIL_REGISTER(reg, sp)
#else
#define MOSAIC_VK_BINDING(b, s)       [[vk::binding(b, s)]]
#define MOSAIC_VK_IMAGE_FORMAT(fmt)   [vk::image_format(fmt)]
#define MOSAIC_VK_LOCATION(loc)       [[vk::location(loc)]]
#define MOSAIC_PUSH_CONSTANT          [[vk::push_constant]]
#define MOSAIC_PUSH_CONSTANT_REGISTER
#define MOSAIC_DXIL_REGISTER(reg, sp)
#endif
#endif /* MOSAIC_COMMON_MACROS_DEFINED */
