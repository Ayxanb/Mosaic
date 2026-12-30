#include "platform/sdl3/surface.hpp"
#include "vk_rhi.hpp"

#include <algorithm>
#include <cstring>
#include <span>

#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "../rhi_log.hpp"

namespace mosaic::rhi::detail {
namespace {
constexpr std::array<VkDescriptorType, TableCount> descriptor_types{
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
    VK_DESCRIPTOR_TYPE_SAMPLER};

VKAPI_ATTR VkBool32 VKAPI_CALL ValidationMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                 VkDebugUtilsMessageTypeFlagsEXT,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *data,
                                                 void *) {
  const char *id = data != nullptr && data->pMessageIdName != nullptr ? data->pMessageIdName : "-";
  const char *msg = data != nullptr && data->pMessage != nullptr ? data->pMessage : "";
  if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
    MOSAIC_LOG_ERROR(logcat::LogRhi, "Vulkan validation [{}]: {}", id, msg);
  else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
    MOSAIC_LOG_WARN(logcat::LogRhi, "Vulkan validation [{}]: {}", id, msg);
  else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
    MOSAIC_LOG_DEBUG(logcat::LogRhi, "Vulkan [{}]: {}", id, msg);
  else
    MOSAIC_LOG_TRACE(logcat::LogRhi, "Vulkan [{}]: {}", id, msg);
  return VK_FALSE;
}

struct Features {
  VkPhysicalDeviceFaultFeaturesEXT fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
  VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR wsi{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR};
  VkPhysicalDeviceVulkan14Features f14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
  VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
  VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
  VkPhysicalDeviceFeatures2 core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};

  /* Appends only the structures the device may be asked about, behind f13. */
  void Chain(bool has_v14, bool has_wsi, bool has_fault) {
    void *tail = has_fault ? &fault : nullptr;
    if (has_wsi) {
      wsi.pNext = tail;
      tail = &wsi;
    }
    if (has_v14) {
      f14.pNext = tail;
      tail = &f14;
    }
    f13.pNext = tail;
  }

  bool Required() const {
    /* shaderDrawParameters: engine vertex shaders read SV_StartInstanceLocation. */
    return core.features.multiDrawIndirect && core.features.drawIndirectFirstInstance &&
           f11.shaderDrawParameters && f12.drawIndirectCount && f12.timelineSemaphore &&
           f12.descriptorIndexing && f12.runtimeDescriptorArray &&
           f12.descriptorBindingPartiallyBound && f12.descriptorBindingUpdateUnusedWhilePending &&
           f12.descriptorBindingSampledImageUpdateAfterBind &&
           f12.descriptorBindingStorageImageUpdateAfterBind &&
           f12.descriptorBindingStorageBufferUpdateAfterBind &&
           f12.descriptorBindingUniformBufferUpdateAfterBind &&
           f12.shaderSampledImageArrayNonUniformIndexing &&
           f12.shaderStorageImageArrayNonUniformIndexing &&
           f12.shaderStorageBufferArrayNonUniformIndexing &&
           f12.shaderUniformBufferArrayNonUniformIndexing && f12.scalarBlockLayout &&
           f13.synchronization2 && f13.dynamicRendering;
  }
};
struct Candidate {
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  std::array<u32, QueueCount> families{InvalidIndex, InvalidIndex, InvalidIndex};
  bool has_swapchain = false;
  bool has_memory_budget = false;
  bool has_device_fault = false;
  bool has_portability_subset = false;
  const char *maintenance = nullptr;
  VkPhysicalDeviceProperties properties{};
  u32 graphics_timestamp_valid_bits = 0;
  u32 score = 0;
};
} /* namespace */

Result<std::unique_ptr<Backend>> CreateBackend(const DeviceDesc &desc) {
  auto backend = std::make_unique<VulkanBackend>();
  auto result = backend->Initialize(desc);
  if (!result)
    return std::unexpected(result.error());
  return backend;
}

VulkanBackend::~VulkanBackend() {
  if (device) {
    for (auto &cache : thread_command_caches_) {
      for (size_t i = 0; i < QueueCount; ++i)
        for (size_t j = 0; j < cache.sizes[i]; ++j)
          vkDestroyCommandPool(device, cache.pools[i][j].pool, nullptr);
    }
    for (size_t i = 0; i < QueueCount; ++i)
      for (size_t j = 0; j < command_cache_size[i]; ++j)
        vkDestroyCommandPool(device, command_cache[i][j].pool, nullptr);
    for (auto &slot : timestamp_ring_) {
      if (slot.pool) {
        vkDestroyQueryPool(device, slot.pool, nullptr);
        slot.pool = VK_NULL_HANDLE;
      }
    }
    if (!device_lost.load(std::memory_order_relaxed) &&
        dirty_pipelines_.load(std::memory_order_relaxed) > 0u)
      SavePipelineCache();
    DestroyPipelineCache();
    if (layout)
      vkDestroyPipelineLayout(device, layout, nullptr);
    if (descriptor_pool)
      vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
    if (descriptor_layout)
      vkDestroyDescriptorSetLayout(device, descriptor_layout, nullptr);
    for (auto &queue : queues)
      if (queue.timeline)
        vkDestroySemaphore(device, queue.timeline, nullptr);
    if (allocator)
      vmaDestroyAllocator(allocator);
    vkDestroyDevice(device, nullptr);
  }
  surface.reset();
  if (debug) {
    auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
    if (destroy)
      destroy(instance, debug, nullptr);
  }
  if (instance)
    vkDestroyInstance(instance, nullptr);
}

VoidResult VulkanBackend::Initialize(const DeviceDesc &desc) {
  u32 version = 0;
#if defined(MOSAIC_VULKAN_USE_VOLK)
  if (const auto result = volkInitialize(); result != VK_SUCCESS)
    return VkError(result, "Initialize Volk Vulkan loader");
#endif
  if (vkEnumerateInstanceVersion(&version) != VK_SUCCESS || version < VK_API_VERSION_1_3)
    return Failure("RhiDevice requires a Vulkan 1.3+ loader");

  auto available_extensions =
      Enumerated<VkExtensionProperties>([](u32 *count, VkExtensionProperties *items) {
        return vkEnumerateInstanceExtensionProperties(nullptr, count, items);
      });
  if (!available_extensions)
    return std::unexpected(available_extensions.error());
  const auto has_instance_ext = [&](std::string_view name) {
    return std::ranges::any_of(*available_extensions,
                               [&](const auto &ext) { return name == ext.extensionName; });
  };

  std::vector<const char *> extensions;
  bool enable_portability_enumeration = false;
#if defined(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)
  if (has_instance_ext(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
    enable_portability_enumeration = true;
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
  }
#endif
  if (desc.presentation_window.IsValid()) {
    if (!window::IsAlive(desc.presentation_window))
      return Invalid("Invalid presentation window");
    const auto platform_extensions = window::GetVulkanSurfaceExtensions();
    if (platform_extensions.empty())
      return Failure("Vulkan surface extensions are unavailable");
    extensions.insert(extensions.end(), platform_extensions.begin(), platform_extensions.end());
    if (has_instance_ext(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) {
      extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
      if (has_instance_ext(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME))
        extensions.push_back(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
      else if (has_instance_ext(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME))
        extensions.push_back(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
    }
  }
  const char *layer = "VK_LAYER_KHRONOS_validation";
  bool enable_validation_layer = false;
  bool enable_debug_utils = false;
  bool enable_validation_features = false;
  /* Enable VK_EXT_debug_utils whenever available so RenderDoc and profiler
   * captures receive pass labels and object names even without validation. */
  if (has_instance_ext(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
    enable_debug_utils = true;
    extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
  }
  if (desc.validation) {
    auto available_layers = Enumerated<VkLayerProperties>([](u32 *count, VkLayerProperties *items) {
      return vkEnumerateInstanceLayerProperties(count, items);
    });
    if (available_layers) {
      enable_validation_layer = std::ranges::any_of(
          *available_layers, [&](const auto &l) { return std::strcmp(l.layerName, layer) == 0; });
    }
    if (!enable_validation_layer) {
      MOSAIC_LOG_WARN(logcat::LogRhi,
                      "Vulkan validation layer '{}' unavailable; continuing without validation",
                      layer);
    }
    if (!enable_debug_utils) {
      MOSAIC_LOG_WARN(
          logcat::LogRhi,
          "Vulkan instance extension '{}' unavailable; continuing without debug names and "
          "validation messages",
          VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    if (enable_validation_layer) {
      if (has_instance_ext(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME)) {
        enable_validation_features = true;
        extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
      } else {
        MOSAIC_LOG_WARN(logcat::LogRhi,
                        "Vulkan instance extension '{}' unavailable; continuing without extended "
                        "validation features",
                        VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
      }
    }
  }
  const bool attach_debug_messenger = desc.validation && enable_debug_utils;
  auto debug_info =
      VkDebugUtilsMessengerCreateInfoEXT{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
  debug_info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  debug_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
  debug_info.pfnUserCallback = ValidationMessage;
  const VkValidationFeatureEnableEXT sync_validation =
      VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
  VkValidationFeaturesEXT validation{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
  validation.enabledValidationFeatureCount = 1;
  validation.pEnabledValidationFeatures = &sync_validation;
  validation.pNext = attach_debug_messenger ? &debug_info : nullptr;

  VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  application.pApplicationName = "Mosaic";
  application.pEngineName = "Mosaic";
  application.apiVersion = version >= VK_API_VERSION_1_4 ? VK_API_VERSION_1_4 : VK_API_VERSION_1_3;
  VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
#if defined(VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR)
  if (enable_portability_enumeration)
    instance_info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#else
  (void)enable_portability_enumeration;
#endif
  instance_info.pApplicationInfo = &application;
  instance_info.enabledExtensionCount = static_cast<u32>(extensions.size());
  instance_info.ppEnabledExtensionNames = extensions.data();
  if (enable_validation_features) {
    instance_info.pNext = &validation;
  } else if (attach_debug_messenger) {
    instance_info.pNext = &debug_info;
  }
  if (enable_validation_layer) {
    instance_info.enabledLayerCount = 1;
    instance_info.ppEnabledLayerNames = &layer;
    MOSAIC_LOG_INFO(logcat::LogRhi, "Vulkan validation layer enabled");
  }
  if (const auto result = vkCreateInstance(&instance_info, nullptr, &instance);
      result != VK_SUCCESS)
    return VkError(result, "Create Vulkan 1.4 instance");
#if defined(MOSAIC_VULKAN_USE_VOLK)
  volkLoadInstance(instance);
#endif
  if (enable_debug_utils) {
    if (desc.validation) {
      auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
          vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
      if (!create)
        return Failure("Vulkan debug messenger is unavailable");
      if (const auto result = create(instance, &debug_info, nullptr, &debug); result != VK_SUCCESS)
        return VkError(result, "Create Vulkan debug messenger");
    }
    begin_debug_label = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
        vkGetInstanceProcAddr(instance, "vkCmdBeginDebugUtilsLabelEXT"));
    end_debug_label = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
        vkGetInstanceProcAddr(instance, "vkCmdEndDebugUtilsLabelEXT"));
    set_debug_object_name = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
        vkGetInstanceProcAddr(instance, "vkSetDebugUtilsObjectNameEXT"));
  }
  if (desc.presentation_window.IsValid()) {
    MOSAIC_TRY_ASSIGN(surface, CreateSurface(desc.presentation_window));
  }

  auto devices = Enumerated<VkPhysicalDevice>([&](u32 *count, VkPhysicalDevice *output) {
    return vkEnumeratePhysicalDevices(instance, count, output);
  });
  if (!devices)
    return std::unexpected(devices.error());

  Candidate best;
  for (const auto candidate : *devices) {
    Candidate match;
    match.physical = candidate;
    vkGetPhysicalDeviceProperties(candidate, &match.properties);
    if (match.properties.apiVersion < VK_API_VERSION_1_3)
      continue;
    const bool has_v14 = match.properties.apiVersion >= VK_API_VERSION_1_4;
    Features supported;
    const char *maintenance = nullptr;
    auto device_extensions =
        Enumerated<VkExtensionProperties>([&](u32 *count, VkExtensionProperties *output) {
          return vkEnumerateDeviceExtensionProperties(candidate, nullptr, count, output);
        });
    if (!device_extensions)
      return std::unexpected(device_extensions.error());
    const auto has = [&](const char *name) {
      return std::ranges::any_of(*device_extensions, [&](const auto &ext) {
        return std::strcmp(ext.extensionName, name) == 0;
      });
    };
    match.has_memory_budget = has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    match.has_portability_subset = has("VK_KHR_portability_subset");
    if (surface) {
      const auto instance_has = [&](std::string_view name) {
        return std::ranges::find(extensions, name) != extensions.end();
      };
      if (has(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
        match.has_swapchain = true;
        if (instance_has(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME) &&
            has(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
          maintenance = VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
        else if (instance_has(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME) &&
                 has(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
          maintenance = VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
      }
    }
    const bool fault_extension = has(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
    supported.Chain(has_v14, maintenance != nullptr, fault_extension);
    vkGetPhysicalDeviceFeatures2(candidate, &supported.core);
    if (!supported.Required())
      continue;
    if (supported.wsi.swapchainMaintenance1)
      match.maintenance = maintenance;
    match.has_device_fault = fault_extension && supported.fault.deviceFault;

    const auto queue_families =
        EnumeratedVoid<VkQueueFamilyProperties>([&](u32 *count, VkQueueFamilyProperties *output) {
          vkGetPhysicalDeviceQueueFamilyProperties(candidate, count, output);
        });
    for (u32 i = 0; i < static_cast<u32>(queue_families.size()); ++i) {
      const auto flags = queue_families[i].queueFlags;
      if (!queue_families[i].queueCount)
        continue;
      if ((flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
          (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
        if (match.families[0] == InvalidIndex)
          match.families[0] = i;
        if (match.has_swapchain) {
          VkBool32 present = false;
          if (const auto result =
                  vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface->handle, &present);
              result != VK_SUCCESS)
            return VkError(result, "Query Vulkan presentation queue");
          if (present) {
            match.families[0] = i;
            match.score |= 4;
          }
        }
      }
      if ((flags & VK_QUEUE_COMPUTE_BIT) && !(flags & VK_QUEUE_GRAPHICS_BIT))
        match.families[1] = i;
      if ((flags & VK_QUEUE_TRANSFER_BIT) &&
          !(flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
        match.families[2] = i;
    }
    if (match.families[0] == InvalidIndex)
      continue;
    match.graphics_timestamp_valid_bits = queue_families[match.families[0]].timestampValidBits;
    if (!(match.score & 4)) {
      match.has_swapchain = false;
      match.maintenance = nullptr;
    }
    if (match.families[1] == InvalidIndex)
      match.families[1] = match.families[0];
    if (match.families[2] == InvalidIndex)
      match.families[2] = match.families[1];
    if (match.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
      match.score |= 2;
    if (has_v14)
      match.score |= 1;
    if (!best.physical || match.score > best.score)
      best = match;
  }
  if (!best.physical)
    return Failure("No Vulkan 1.3+ device supports RHI queue and bindless requirements");
  physical = best.physical;
  properties = best.properties;
  {
    VkPhysicalDeviceMemoryProperties mem_props{};
    vkGetPhysicalDeviceMemoryProperties(physical, &mem_props);
    u64 device_local_bytes = 0u;
    for (u32 i = 0; i < mem_props.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; ++i) {
      if ((mem_props.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0u)
        device_local_bytes += mem_props.memoryHeaps[i].size;
    }
    const char *type_name = "other";
    switch (properties.deviceType) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
      type_name = "discrete";
      break;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
      type_name = "integrated";
      break;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
      type_name = "virtual";
      break;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
      type_name = "cpu";
      break;
    default:
      break;
    }
    MOSAIC_LOG_INFO(
        logcat::LogRhi,
        "GPU '{}' ({}, vendor 0x{:04X}, device 0x{:04X}, driver 0x{:08X}, Vulkan {}.{}.{}, "
        "{} MiB device-local)",
        static_cast<const char *>(properties.deviceName), type_name, properties.vendorID,
        properties.deviceID, properties.driverVersion, VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), VK_API_VERSION_PATCH(properties.apiVersion),
        device_local_bytes >> 20u);
  }
  const bool has_v14 = properties.apiVersion >= VK_API_VERSION_1_4;
  Features supported;
  supported.Chain(has_v14, best.maintenance != nullptr, false);
  vkGetPhysicalDeviceFeatures2(physical, &supported.core);
  VkPhysicalDeviceVulkan14Properties v14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_PROPERTIES};
  VkPhysicalDeviceVulkan12Properties v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
                                         has_v14 ? static_cast<void *>(&v14) : nullptr};
  VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &v12};
  vkGetPhysicalDeviceProperties2(physical, &props);
  caps.tile_local_read = has_v14 && supported.f14.dynamicRenderingLocalRead;
  caps.tile_local_read_depth_stencil =
      caps.tile_local_read && v14.dynamicRenderingLocalReadDepthStencilAttachments;
  caps.tile_local_read_multisampled =
      caps.tile_local_read && v14.dynamicRenderingLocalReadMultisampledAttachments;
  anisotropy = supported.core.features.samplerAnisotropy;
  fill_non_solid = supported.core.features.fillModeNonSolid;
  depth_clamp = supported.core.features.depthClamp;
  caps.sampler_anisotropy = anisotropy;
  caps.max_sampler_anisotropy = anisotropy ? props.properties.limits.maxSamplerAnisotropy : 1.0f;
  caps.depth_clamp = depth_clamp;
  caps.shader_clip_distance = supported.core.features.shaderClipDistance != 0;
  independent_blend = supported.core.features.independentBlend;
  depth_bias_clamp = supported.core.features.depthBiasClamp;
  caps.depth_resolve_min = (v12.supportedDepthResolveModes & VK_RESOLVE_MODE_MIN_BIT) != 0;
  caps.depth_resolve_max = (v12.supportedDepthResolveModes & VK_RESOLVE_MODE_MAX_BIT) != 0;
  caps.independent_depth_stencil_resolve = v12.independentResolve == VK_TRUE;
  if (props.properties.limits.timestampPeriod > 0.0f && best.graphics_timestamp_valid_bits > 0u) {
    timestamp_period_ns = static_cast<f64>(props.properties.limits.timestampPeriod);
    timestamp_valid_bits = best.graphics_timestamp_valid_bits;
  }

  Features enabled;
  enabled.core.features.multiDrawIndirect = enabled.core.features.drawIndirectFirstInstance =
      VK_TRUE;
  enabled.core.features.samplerAnisotropy = anisotropy;
  enabled.core.features.fillModeNonSolid = fill_non_solid;
  enabled.core.features.depthClamp = depth_clamp;
  enabled.core.features.shaderClipDistance = caps.shader_clip_distance ? VK_TRUE : VK_FALSE;
  enabled.core.features.independentBlend = independent_blend;
  enabled.core.features.depthBiasClamp = depth_bias_clamp;
  enabled.core.features.textureCompressionBC = supported.core.features.textureCompressionBC;
  enabled.core.features.textureCompressionETC2 = supported.core.features.textureCompressionETC2;
  enabled.core.features.textureCompressionASTC_LDR =
      supported.core.features.textureCompressionASTC_LDR;
  caps.shader_int64 = supported.core.features.shaderInt64;
  enabled.core.features.shaderInt64 = caps.shader_int64;
  caps.tessellation_shader = supported.core.features.tessellationShader != 0;
  caps.integrated_gpu = (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
  caps.max_tessellation_patch_size =
      caps.tessellation_shader ? props.properties.limits.maxTessellationPatchSize : 0u;
  enabled.core.features.tessellationShader = caps.tessellation_shader ? VK_TRUE : VK_FALSE;
  enabled.core.features.shaderStorageImageExtendedFormats =
      supported.core.features.shaderStorageImageExtendedFormats;
  enabled.f12.samplerMirrorClampToEdge = supported.f12.samplerMirrorClampToEdge;
  mirror_clamp = enabled.f12.samplerMirrorClampToEdge;
  enabled.f12.timelineSemaphore = enabled.f12.drawIndirectCount = VK_TRUE;
  enabled.f12.descriptorIndexing = enabled.f12.runtimeDescriptorArray = VK_TRUE;
  enabled.f12.descriptorBindingPartiallyBound =
      enabled.f12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
  enabled.f12.descriptorBindingSampledImageUpdateAfterBind =
      enabled.f12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
  enabled.f12.descriptorBindingStorageBufferUpdateAfterBind =
      enabled.f12.descriptorBindingUniformBufferUpdateAfterBind = VK_TRUE;
  enabled.f12.shaderSampledImageArrayNonUniformIndexing =
      enabled.f12.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
  enabled.f12.shaderStorageBufferArrayNonUniformIndexing =
      enabled.f12.shaderUniformBufferArrayNonUniformIndexing = VK_TRUE;
  enabled.f11.shaderDrawParameters = VK_TRUE;
  enabled.f12.scalarBlockLayout = supported.f12.scalarBlockLayout;
  enabled.f13.dynamicRendering = enabled.f13.synchronization2 = VK_TRUE;
  enabled.f13.maintenance4 = supported.f13.maintenance4;
  pipeline_cache_control = supported.f13.pipelineCreationCacheControl != 0;
  enabled.f13.pipelineCreationCacheControl = supported.f13.pipelineCreationCacheControl;
  enabled.f13.shaderDemoteToHelperInvocation = supported.f13.shaderDemoteToHelperInvocation;
  enabled.f14.dynamicRenderingLocalRead = caps.tile_local_read;
  enabled.fault.deviceFault = best.has_device_fault ? VK_TRUE : VK_FALSE;
  enabled.Chain(has_v14, best.maintenance != nullptr, best.has_device_fault);
  std::vector<const char *> device_extensions;
  if (best.has_swapchain)
    device_extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
  if (best.has_memory_budget)
    device_extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
  if (best.has_portability_subset)
    device_extensions.push_back("VK_KHR_portability_subset");
  if (best.maintenance) {
    device_extensions.push_back(best.maintenance);
    enabled.wsi.swapchainMaintenance1 = VK_TRUE;
  }
  if (best.has_device_fault)
    device_extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);

  std::vector<VkDeviceQueueCreateInfo> queue_infos;
  const float priority = 1.0f;
  for (size_t i = 0; i < QueueCount; ++i) {
    const u32 family = best.families[i];
    auto it = std::ranges::find(families, family);
    if (it != families.end()) {
      canonical[i] =
          static_cast<QueueType>(std::ranges::find(best.families, family) - best.families.begin());
      continue;
    }
    families.push_back(family);
    queues[i].family = family;
    queue_infos.push_back(
        {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority});
  }
  VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &enabled.core};
  device_info.queueCreateInfoCount = static_cast<u32>(queue_infos.size());
  device_info.pQueueCreateInfos = queue_infos.data();
  device_info.enabledExtensionCount = static_cast<u32>(device_extensions.size());
  device_info.ppEnabledExtensionNames = device_extensions.data();
  if (const auto result = vkCreateDevice(physical, &device_info, nullptr, &device);
      result != VK_SUCCESS)
    return VkError(result, "Create Vulkan logical device");
#if defined(MOSAIC_VULKAN_USE_VOLK)
  volkLoadDevice(device);
#endif
  caps.presentation = best.has_swapchain;
  if (best.has_device_fault) {
    get_fault_info = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(
        vkGetDeviceProcAddr(device, "vkGetDeviceFaultInfoEXT"));
    caps.device_fault = get_fault_info != nullptr;
  }
  if (best.maintenance) {
    const bool khr =
        std::strcmp(best.maintenance, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME) == 0;
    release_images = reinterpret_cast<PFN_vkReleaseSwapchainImagesKHR>(vkGetDeviceProcAddr(
        device, khr ? "vkReleaseSwapchainImagesKHR" : "vkReleaseSwapchainImagesEXT"));
  }
  for (auto &queue : queues) {
    if (queue.family == InvalidIndex)
      continue;
    vkGetDeviceQueue(device, queue.family, 0, &queue.queue);
    if (const auto result = CreateTimeline(device, &queue.timeline); result != VK_SUCCESS)
      return VkError(result, "Create queue timeline");
  }
  VmaVulkanFunctions functions{};
  functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
  functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
  VmaAllocatorCreateInfo alloc{};
  alloc.pVulkanFunctions = &functions;
  if (best.has_memory_budget)
    alloc.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
  if (enabled.f13.maintenance4)
    alloc.flags |= VMA_ALLOCATOR_CREATE_KHR_MAINTENANCE4_BIT;
  alloc.instance = instance;
  alloc.physicalDevice = physical;
  alloc.device = device;
  alloc.vulkanApiVersion = has_v14 ? VK_API_VERSION_1_4 : VK_API_VERSION_1_3;
  if (const auto result = vmaCreateAllocator(&alloc, &allocator); result != VK_SUCCESS)
    return VkError(result, "Create Vulkan allocator");
  if (auto result = InitializeDescriptors(v12); !result)
    return result;
  if (timestamp_period_ns > 0.0) {
    VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpci.queryCount = kMaxGpuPassTimings * 2u;
    for (u32 i = 0; i < kTimestampRingSize; ++i) {
      if (const auto result = vkCreateQueryPool(device, &qpci, nullptr, &timestamp_ring_[i].pool);
          result != VK_SUCCESS) {
        MOSAIC_LOG_WARN(logcat::LogRhi,
                        "Creating GPU timestamp query pool failed ({}); GPU pass timings disabled",
                        VkResultName(result));
        for (u32 j = 0; j < i; ++j) {
          vkDestroyQueryPool(device, timestamp_ring_[j].pool, nullptr);
          timestamp_ring_[j].pool = VK_NULL_HANDLE;
        }
        timestamp_period_ns = 0.0;
        timestamp_valid_bits = 0u;
        break;
      }
    }
  }
  LoadPipelineCache(desc.app_name);
  return {};
}

VoidResult VulkanBackend::InitializeDescriptors(const VkPhysicalDeviceVulkan12Properties &limits) {
  const u32 overall = std::min(limits.maxUpdateAfterBindDescriptorsInAllPools,
                               limits.maxPerStageUpdateAfterBindResources);
  std::array<u32, TableCount> desired{
      std::min({16384u, limits.maxDescriptorSetUpdateAfterBindSampledImages,
                limits.maxPerStageDescriptorUpdateAfterBindSampledImages}),
      std::min({4096u, limits.maxDescriptorSetUpdateAfterBindStorageImages,
                limits.maxPerStageDescriptorUpdateAfterBindStorageImages}),
      std::min({8192u, limits.maxDescriptorSetUpdateAfterBindStorageBuffers,
                limits.maxPerStageDescriptorUpdateAfterBindStorageBuffers}),
      std::min({2048u, limits.maxDescriptorSetUpdateAfterBindUniformBuffers,
                limits.maxPerStageDescriptorUpdateAfterBindUniformBuffers}),
      std::min({256u, limits.maxDescriptorSetUpdateAfterBindSamplers,
                limits.maxPerStageDescriptorUpdateAfterBindSamplers})};
  const u64 desired_sum = u64{desired[0]} + desired[1] + desired[2] + desired[3] + desired[4];
  if (desired_sum > overall) {
    if (overall < 10u)
      return Failure("Vulkan descriptor indexing limits cannot support the RHI");
    desired[4] = std::min(desired[4], std::max(2u, overall / 8u));
    desired[3] = std::min(desired[3], std::max(2u, overall / 8u));
    const u32 remaining = overall - desired[3] - desired[4];
    const u64 large_sum = u64{desired[0]} + desired[1] + desired[2];
    if (large_sum > 0u) {
      desired[0] = std::max(2u, static_cast<u32>((u64{desired[0]} * remaining) / large_sum));
      desired[1] = std::max(2u, static_cast<u32>((u64{desired[1]} * remaining) / large_sum));
      desired[2] = std::max(2u, static_cast<u32>((u64{desired[2]} * remaining) / large_sum));
      while (u64{desired[0]} + desired[1] + desired[2] > remaining) {
        size_t largest = 0u;
        for (size_t k = 1u; k < 3u; ++k) {
          if (desired[k] > desired[largest])
            largest = k;
        }
        if (desired[largest] <= 2u)
          break;
        --desired[largest];
      }
    }
  }
  caps.descriptor_capacity = desired;
  if (caps.descriptor_capacity[static_cast<size_t>(DescriptorTable::UniformBuffer)] <= 32u) {
    MOSAIC_LOG_WARN(logcat::LogRhi,
                    "Uniform buffer bindless table capped at {} slots by device limits; "
                    "prefer storage buffers for bulk uniform data",
                    caps.descriptor_capacity[static_cast<size_t>(DescriptorTable::UniformBuffer)]);
  }
  VkShaderStageFlags stages =
      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
  if (caps.tessellation_shader)
    stages |=
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
  std::array<VkDescriptorSetLayoutBinding, TableCount> bindings{};
  std::array<VkDescriptorBindingFlags, TableCount> flags{};
  std::array<VkDescriptorPoolSize, TableCount> pool_sizes{};
  for (u32 i = 0; i < TableCount; ++i) {
    const u32 capacity = caps.descriptor_capacity[i];
    if (capacity <= 1u)
      return Failure("Vulkan descriptor indexing limits cannot support the RHI");
    bindings[i] = {i, descriptor_types[i], capacity, stages, nullptr};
    flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
               VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
               VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    pool_sizes[i] = {descriptor_types[i], capacity};
    /* Reserve bindless slot 0 as the universal invalid/unbound sentinel. */
    for (u32 slot = 1; slot < capacity; ++slot)
      free_slots[i].push_back(slot);
  }
  const VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr,
      static_cast<u32>(TableCount), flags.data()};
  const VkDescriptorSetLayoutCreateInfo layout_info{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &binding_flags,
      VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, static_cast<u32>(TableCount),
      bindings.data()};
  if (const auto result =
          vkCreateDescriptorSetLayout(device, &layout_info, nullptr, &descriptor_layout);
      result != VK_SUCCESS)
    return VkError(result, "Create bindless layout");
  const VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                        nullptr,
                                        VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                                        1,
                                        static_cast<u32>(TableCount),
                                        pool_sizes.data()};
  if (const auto result = vkCreateDescriptorPool(device, &pool, nullptr, &descriptor_pool);
      result != VK_SUCCESS)
    return VkError(result, "Create bindless descriptor pool");
  const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             nullptr, descriptor_pool, 1, &descriptor_layout};
  if (const auto result = vkAllocateDescriptorSets(device, &allocate, &descriptor_set);
      result != VK_SUCCESS)
    return VkError(result, "Allocate bindless descriptor set");
  /* Clamp push constant budget to kPortableMaxPushConstants (128 bytes /
   * 32 DWORDs) so shaders stay portable across DX12's 64-DWORD root signature
   * and Vulkan's 128-byte guaranteed minimum. */
  caps.push_constant_bytes =
      std::min<u32>(kPortableMaxPushConstants, properties.limits.maxPushConstantsSize);
  const VkPushConstantRange constants{stages, 0, caps.push_constant_bytes};
  const VkPipelineLayoutCreateInfo pipeline{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                            nullptr,
                                            0,
                                            1,
                                            &descriptor_layout,
                                            caps.push_constant_bytes ? 1u : 0u,
                                            caps.push_constant_bytes ? &constants : nullptr};
  return VkStatus(vkCreatePipelineLayout(device, &pipeline, nullptr, &layout),
                  "Create RHI pipeline layout");
}

VoidResult VulkanBackend::BindDescriptor(VulkanObject &object, DescriptorTable table,
                                         const VkDescriptorImageInfo *image,
                                         const VkDescriptorBufferInfo *buffer) {
  std::scoped_lock lock(descriptor_mutex);
  const auto index = static_cast<size_t>(table);
  auto &entries = free_slots[index];
  if (entries.empty())
    return Failure("Vulkan descriptor table exhausted");
  object.descriptor[index] = entries.front();
  entries.pop_front();
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = descriptor_set;
  write.dstBinding = static_cast<u32>(index);
  write.dstArrayElement = object.descriptor[index];
  write.descriptorCount = 1;
  write.descriptorType = descriptor_types[index];
  write.pImageInfo = image;
  write.pBufferInfo = buffer;
  vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
  return {};
}

Result<u64> VulkanBackend::Query(QueueType queue) {
  u64 value = 0;
  if (const auto result = vkGetSemaphoreCounterValue(device, Queue(queue).timeline, &value);
      result != VK_SUCCESS)
    return VkError(result, "Query Vulkan timeline");
  return value;
}
Result<bool> VulkanBackend::Wait(QueueType queue, u64 value, u64 timeout) {
  const auto result = WaitTimeline(device, Queue(queue).timeline, value, timeout);
  if (result == VK_TIMEOUT)
    return false;
  if (result != VK_SUCCESS)
    return VkError(result, "Wait for Vulkan timeline");
  return true;
}
VoidResult VulkanBackend::Drain() {
  return VkStatus(vkDeviceWaitIdle(device), "Drain Vulkan device");
}

MemoryBudget VulkanBackend::QueryMemoryBudget() const {
  MemoryBudget result{};
  if (physical == VK_NULL_HANDLE || allocator == VK_NULL_HANDLE)
    return result;
  VkPhysicalDeviceMemoryProperties mem_props{};
  vkGetPhysicalDeviceMemoryProperties(physical, &mem_props);
  VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
  vmaGetHeapBudgets(allocator, budgets);
  u64 used_bytes = 0;
  u64 budget_bytes = 0;
  for (u32 i = 0; i < mem_props.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; ++i) {
    if ((mem_props.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0u) {
      used_bytes += budgets[i].usage;
      budget_bytes += budgets[i].budget;
    }
  }
  constexpr f32 kBytesToMb = 1.0f / (1024.0f * 1024.0f);
  result.device_used_bytes = used_bytes;
  result.device_budget_bytes = budget_bytes;
  result.device_used_mb = static_cast<f32>(used_bytes) * kBytesToMb;
  result.device_budget_mb = static_cast<f32>(budget_bytes) * kBytesToMb;
  return result;
}

void VulkanBackend::OnDeviceLost() {
  if (!get_fault_info) {
    MOSAIC_LOG_ERROR(logcat::LogRhi, "Vulkan device lost; VK_EXT_device_fault is unavailable");
    return;
  }
  VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
  if (const auto result = get_fault_info(device, &counts, nullptr); result != VK_SUCCESS) {
    MOSAIC_LOG_ERROR(logcat::LogRhi, "Vulkan device lost; fault query failed ({})",
                     VkResultName(result));
    return;
  }
  /* The vendor binary crash dump is not collected. */
  counts.vendorBinarySize = 0;
  std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
  std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
  VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
  info.pAddressInfos = addresses.data();
  info.pVendorInfos = vendor.data();
  if (const auto result = get_fault_info(device, &counts, &info);
      result != VK_SUCCESS && result != VK_INCOMPLETE) {
    MOSAIC_LOG_ERROR(logcat::LogRhi, "Vulkan device lost; fault query failed ({})",
                     VkResultName(result));
    return;
  }
  MOSAIC_LOG_ERROR(logcat::LogRhi, "Vulkan device lost: {}",
                   static_cast<const char *>(info.description));
  for (u32 i = 0; i < counts.addressInfoCount; ++i)
    MOSAIC_LOG_ERROR(logcat::LogRhi, "  fault address 0x{:016X} (type {}, precision 0x{:X})",
                     static_cast<u64>(addresses[i].reportedAddress),
                     static_cast<i32>(addresses[i].addressType),
                     static_cast<u64>(addresses[i].addressPrecision));
  for (u32 i = 0; i < counts.vendorInfoCount; ++i)
    MOSAIC_LOG_ERROR(logcat::LogRhi, "  vendor fault '{}' (code 0x{:X}, data 0x{:X})",
                     static_cast<const char *>(vendor[i].description),
                     static_cast<u64>(vendor[i].vendorFaultCode),
                     static_cast<u64>(vendor[i].vendorFaultData));
}

void VulkanBackend::SetDebugObjectName(VkObjectType type, u64 handle,
                                       std::string_view name) const noexcept {
  if (!set_debug_object_name || device == VK_NULL_HANDLE || handle == 0u || name.empty()) {
    return;
  }
  char name_buf[256];
  const size_t copy_len = std::min(name.size(), sizeof(name_buf) - 1u);
  std::memcpy(name_buf, name.data(), copy_len);
  name_buf[copy_len] = '\0';
  VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
  info.objectType = type;
  info.objectHandle = handle;
  info.pObjectName = name_buf;
  (void)set_debug_object_name(device, &info);
}

void VulkanBackend::LoadPipelineCache(std::string_view app_name) {
  /* Per-user and writable even for read-only installs:
   * UserDataDir(app_name)/cache/pipeline.gcache, beside the app's logs and crash dumps. */
  if (const std::string root = platform::fs::UserDataDir(app_name); !root.empty()) {
    pipeline_cache_path = PathFromUtf8<std::filesystem::path>(root) / "cache" / "pipeline.gcache";
  }

  std::vector<u8> data;
  if (!pipeline_cache_path.empty()) {
    std::error_code ec;
    if (std::filesystem::exists(pipeline_cache_path, ec)) {
      std::vector<std::byte> raw;
      if (platform::fs::ReadFile(pipeline_cache_path, &raw) && !raw.empty()) {
        data.resize(raw.size());
        std::memcpy(data.data(), raw.data(), raw.size());
      }
    }
  }

  /* Validate full VkPipelineCacheHeaderVersionOne header (headerSize,
   * headerVersion, vendorID, deviceID, pipelineCacheUUID). */
  bool cache_invalid = false;
  if (!data.empty()) {
    if (data.size() < sizeof(VkPipelineCacheHeaderVersionOne)) {
      cache_invalid = true;
    } else {
      VkPipelineCacheHeaderVersionOne header{};
      std::memcpy(&header, data.data(), sizeof(header));
      if (header.headerSize < sizeof(VkPipelineCacheHeaderVersionOne) ||
          header.headerSize > data.size() ||
          header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE ||
          header.vendorID != properties.vendorID || header.deviceID != properties.deviceID ||
          std::memcmp(header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE) != 0) {
        cache_invalid = true;
      }
    }
    if (cache_invalid) {
      MOSAIC_LOG_INFO(logcat::LogRhi, "Pipeline cache '{}' is stale or corrupt; rebuilding it",
                      PathArg(pipeline_cache_path).Utf8());
      data.clear();
      std::error_code rm_ec;
      std::filesystem::remove(pipeline_cache_path, rm_ec);
    }
  }

  VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  ci.initialDataSize = data.size();
  ci.pInitialData = data.empty() ? nullptr : data.data();

  VkResult r = vkCreatePipelineCache(device, &ci, nullptr, &pipeline_cache);
  if (r != VK_SUCCESS && !data.empty()) {
    MOSAIC_LOG_WARN(
        logcat::LogRhi,
        "Driver rejected cached pipeline data ({}); deleting the cache and starting empty",
        VkResultName(r));
    std::error_code rm_ec;
    std::filesystem::remove(pipeline_cache_path, rm_ec);
    ci.initialDataSize = 0;
    ci.pInitialData = nullptr;
    r = vkCreatePipelineCache(device, &ci, nullptr, &pipeline_cache);
  }
  if (r != VK_SUCCESS) {
    MOSAIC_LOG_WARN(logcat::LogRhi, "Creating pipeline cache failed ({}); continuing without one",
                    VkResultName(r));
    pipeline_cache = VK_NULL_HANDLE;
  }
}

VoidResult VulkanBackend::SavePipelineCacheImpl() const {
  std::scoped_lock lock(pipeline_cache_mutex_);
  if (device == VK_NULL_HANDLE || pipeline_cache == VK_NULL_HANDLE || pipeline_cache_path.empty())
    return {};
  size_t sz = 0;
  if (const auto r = vkGetPipelineCacheData(device, pipeline_cache, &sz, nullptr); r != VK_SUCCESS)
    return VkError(r, "Query Vulkan pipeline cache size");
  if (sz == 0)
    return {};
  std::vector<u8> data(sz);
  if (const auto r = vkGetPipelineCacheData(device, pipeline_cache, &sz, data.data());
      r != VK_SUCCESS)
    return VkError(r, "Read Vulkan pipeline cache data");
  return platform::fs::WriteFileAtomic(pipeline_cache_path,
                                       std::as_bytes(std::span{data.data(), sz}));
}

void VulkanBackend::SavePipelineCache() const {
  if (auto r = SavePipelineCacheImpl(); !r) {
    MOSAIC_LOG_WARN(logcat::LogRhi,
                    "Saving pipeline cache to '{}' failed: {}; pipelines recompile next launch",
                    PathArg(pipeline_cache_path).Utf8(), r.error().message);
  }
}

VoidResult VulkanBackend::FlushPipelineCache() {
  if (device_lost.load(std::memory_order_acquire))
    return std::unexpected(Error{ErrorCategory::DeviceLost, "RHI device is lost"});
  auto result = SavePipelineCacheImpl();
  if (result)
    dirty_pipelines_.store(0u, std::memory_order_relaxed);
  return result;
}

void VulkanBackend::NotePipelineCompiled() noexcept {
  dirty_pipelines_.fetch_add(1u, std::memory_order_relaxed);
}

void VulkanBackend::DestroyPipelineCache() noexcept {
  if (device != VK_NULL_HANDLE && pipeline_cache != VK_NULL_HANDLE) {
    vkDestroyPipelineCache(device, pipeline_cache, nullptr);
    pipeline_cache = VK_NULL_HANDLE;
  }
}
} /* namespace mosaic::rhi::detail */
