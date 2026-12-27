/* VMA single-translation-unit definition. Keep this file otherwise empty. */

#define VMA_IMPLEMENTATION

#ifdef MOSAIC_DEBUG
#define VMA_LEAK_LOG_FORMAT(...) ((void)0)
#endif

#ifdef _MSC_VER
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#if defined(MOSAIC_VULKAN_USE_VOLK)
#include <volk.h>
#endif
#include <vk_mem_alloc.h>

#ifdef _MSC_VER
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
