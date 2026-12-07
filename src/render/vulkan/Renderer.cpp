#include "krakenwx/render/vulkan/Renderer.hpp"
#include "krakenwx/core/Log.hpp"

#include "ShaderSources.hpp"
#include "render/Parameters.hpp"

#include <drm_fourcc.h>
#include <shaderc/shaderc.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

namespace kwx::render::vulkan {

using namespace detail;

struct Renderer::Procs {
  PFN_vkCreateDebugUtilsMessengerEXT createMessenger = nullptr;
  PFN_vkDestroyDebugUtilsMessengerEXT destroyMessenger = nullptr;
  PFN_vkGetMemoryFdPropertiesKHR memoryFdProperties = nullptr;
  PFN_vkGetSemaphoreFdKHR getSemaphoreFd = nullptr;
  PFN_vkImportSemaphoreFdKHR importSemaphoreFd = nullptr;
  PFN_vkCmdPushDescriptorSetKHR pushDescriptorSet = nullptr;
};

namespace {

constexpr std::uint32_t kQuadVert[] = {
#include "spirv/QuadVert.inc"
};
constexpr std::uint32_t kTextureFrag[] = {
#include "spirv/TextureFrag.inc"
};
constexpr std::uint32_t kRectFrag[] = {
#include "spirv/RectFrag.inc"
};
constexpr std::uint32_t kFullscreenVert[] = {
#include "spirv/FullscreenVert.inc"
};
constexpr std::uint32_t kEncodeFrag[] = {
#include "spirv/EncodeFrag.inc"
};

struct FormatEntry {
  std::uint32_t fourcc;
  VkFormat format;
  bool opaque;
};

constexpr std::array<FormatEntry, 13> kFormats{{
    {DRM_FORMAT_ARGB8888, VK_FORMAT_B8G8R8A8_UNORM, false},
    {DRM_FORMAT_XRGB8888, VK_FORMAT_B8G8R8A8_UNORM, true},
    {DRM_FORMAT_ABGR8888, VK_FORMAT_R8G8B8A8_UNORM, false},
    {DRM_FORMAT_XBGR8888, VK_FORMAT_R8G8B8A8_UNORM, true},
    {DRM_FORMAT_ARGB2101010, VK_FORMAT_A2R10G10B10_UNORM_PACK32, false},
    {DRM_FORMAT_XRGB2101010, VK_FORMAT_A2R10G10B10_UNORM_PACK32, true},
    {DRM_FORMAT_ABGR2101010, VK_FORMAT_A2B10G10R10_UNORM_PACK32, false},
    {DRM_FORMAT_XBGR2101010, VK_FORMAT_A2B10G10R10_UNORM_PACK32, true},
    {DRM_FORMAT_ABGR16161616F, VK_FORMAT_R16G16B16A16_SFLOAT, false},
    {DRM_FORMAT_XBGR16161616F, VK_FORMAT_R16G16B16A16_SFLOAT, true},
    {DRM_FORMAT_ABGR16161616, VK_FORMAT_R16G16B16A16_UNORM, false},
    {DRM_FORMAT_XBGR16161616, VK_FORMAT_R16G16B16A16_UNORM, true},
    {DRM_FORMAT_RGB565, VK_FORMAT_R5G6B5_UNORM_PACK16, true},
}};

const FormatEntry *formatEntry(std::uint32_t fourcc) {
  for (const auto &entry : kFormats)
    if (entry.fourcc == fourcc)
      return &entry;
  return nullptr;
}

constexpr std::array<std::string_view, 6> kDeviceExtensions{
    VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
    VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
    VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
    VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
    VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
};

VKAPI_ATTR VkBool32 VKAPI_CALL
debugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
             VkDebugUtilsMessageTypeFlagsEXT,
             const VkDebugUtilsMessengerCallbackDataEXT *data, void *) {
  if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
    logWarning("Vulkan: %s", data->pMessage);
  else
    logInfo("Vulkan: %s", data->pMessage);
  return VK_FALSE;
}

float halfToFloat(std::uint16_t half) {
  const std::uint32_t sign = (half >> 15) & 1;
  const std::uint32_t exponent = (half >> 10) & 0x1f;
  const std::uint32_t mantissa = half & 0x3ff;
  float value;
  if (exponent == 0)
    value = std::ldexp(static_cast<float>(mantissa), -24);
  else if (exponent == 31)
    value = mantissa ? NAN : INFINITY;
  else
    value = std::ldexp(static_cast<float>(mantissa | 0x400),
                       static_cast<int>(exponent) - 25);
  return sign ? -value : value;
}

std::uint8_t toByte(float value) {
  return static_cast<std::uint8_t>(
      std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
}

int bytesPerTexel(VkFormat format) {
  switch (format) {
  case VK_FORMAT_R16G16B16A16_SFLOAT:
  case VK_FORMAT_R16G16B16A16_UNORM:
    return 8;
  case VK_FORMAT_R5G6B5_UNORM_PACK16:
    return 2;
  default:
    return 4;
  }
}

// One texel of `format` as RGBA bytes.
std::array<std::uint8_t, 4> unpack(VkFormat format, const std::uint8_t *p) {
  std::uint32_t word;
  switch (format) {
  case VK_FORMAT_R8G8B8A8_UNORM:
    return {p[0], p[1], p[2], p[3]};
  case VK_FORMAT_B8G8R8A8_UNORM:
    return {p[2], p[1], p[0], p[3]};
  case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    std::memcpy(&word, p, 4);
    return {static_cast<std::uint8_t>((word & 0x3ff) >> 2),
            static_cast<std::uint8_t>(((word >> 10) & 0x3ff) >> 2),
            static_cast<std::uint8_t>(((word >> 20) & 0x3ff) >> 2),
            static_cast<std::uint8_t>((word >> 30) * 85)};
  case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    std::memcpy(&word, p, 4);
    return {static_cast<std::uint8_t>(((word >> 20) & 0x3ff) >> 2),
            static_cast<std::uint8_t>(((word >> 10) & 0x3ff) >> 2),
            static_cast<std::uint8_t>((word & 0x3ff) >> 2),
            static_cast<std::uint8_t>((word >> 30) * 85)};
  case VK_FORMAT_R16G16B16A16_SFLOAT: {
    std::uint16_t h[4];
    std::memcpy(h, p, 8);
    return {toByte(halfToFloat(h[0])), toByte(halfToFloat(h[1])),
            toByte(halfToFloat(h[2])), toByte(halfToFloat(h[3]))};
  }
  case VK_FORMAT_R16G16B16A16_UNORM: {
    std::uint16_t h[4];
    std::memcpy(h, p, 8);
    return {static_cast<std::uint8_t>(h[0] >> 8),
            static_cast<std::uint8_t>(h[1] >> 8),
            static_cast<std::uint8_t>(h[2] >> 8),
            static_cast<std::uint8_t>(h[3] >> 8)};
  }
  case VK_FORMAT_R5G6B5_UNORM_PACK16: {
    std::uint16_t v;
    std::memcpy(&v, p, 2);
    return {static_cast<std::uint8_t>(((v >> 11) & 0x1f) * 255 / 31),
            static_cast<std::uint8_t>(((v >> 5) & 0x3f) * 255 / 63),
            static_cast<std::uint8_t>((v & 0x1f) * 255 / 31), 255};
  }
  default:
    return {0, 0, 0, 0};
  }
}

VkImageMemoryBarrier2 imageBarrier(VkImage image, VkImageLayout from,
                                   VkImageLayout to) {
  VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.srcAccessMask =
      VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.dstAccessMask =
      VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.oldLayout = from;
  barrier.newLayout = to;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  return barrier;
}

void recordBarrier(VkCommandBuffer commands,
                   const VkImageMemoryBarrier2 &barrier) {
  VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers = &barrier;
  vkCmdPipelineBarrier2(commands, &dependency);
}

} // namespace

// ---------------------------------------------------------------------------
// Renderer setup

Renderer::Renderer() : procs_(std::make_unique<Procs>()) {}

std::unique_ptr<Renderer> Renderer::create(gfx::Device &device) {
  std::unique_ptr<Renderer> renderer(new Renderer);
  if (!renderer->initialize(device))
    return nullptr;
  return renderer;
}

bool Renderer::initialize(gfx::Device &device) {
  return createInstance() && pickDevice(device) && createDevice() &&
         createPipelineObjects();
}

bool Renderer::createInstance() {
  std::uint32_t count = 0;
  vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> available(count);
  vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
  const bool debugUtils =
      std::ranges::any_of(available, [](const VkExtensionProperties &e) {
        return std::string_view(e.extensionName) ==
               VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
      });

  VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  application.pApplicationName = "KrakenWX";
  application.pEngineName = "KrakenWX";
  application.apiVersion = VK_API_VERSION_1_3;
  const char *extensions[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  info.pApplicationInfo = &application;
  info.enabledExtensionCount = debugUtils ? 1 : 0;
  info.ppEnabledExtensionNames = extensions;
  if (vkCreateInstance(&info, nullptr, &instance_) != VK_SUCCESS) {
    logCritical("Vulkan: no Vulkan 1.3 instance.");
    return false;
  }
  if (debugUtils) {
    procs_->createMessenger =
        reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
    procs_->destroyMessenger =
        reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_,
                                  "vkDestroyDebugUtilsMessengerEXT"));
    VkDebugUtilsMessengerCreateInfoEXT messenger{
        VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    messenger.pfnUserCallback = debugMessage;
    if (procs_->createMessenger)
      procs_->createMessenger(instance_, &messenger, nullptr, &messenger_);
  }
  return true;
}

bool Renderer::pickDevice(gfx::Device &device) {
  std::uint32_t count = 0;
  vkEnumeratePhysicalDevices(instance_, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  vkEnumeratePhysicalDevices(instance_, &count, devices.data());
  const auto wantedMajor = static_cast<std::int64_t>(major(device.id()));
  const auto wantedMinor = static_cast<std::int64_t>(minor(device.id()));
  for (VkPhysicalDevice candidate : devices) {
    std::uint32_t extensionCount = 0;
    vkEnumerateDeviceExtensionProperties(candidate, nullptr, &extensionCount,
                                         nullptr);
    std::vector<VkExtensionProperties> extensions(extensionCount);
    vkEnumerateDeviceExtensionProperties(candidate, nullptr, &extensionCount,
                                         extensions.data());
    const auto has = [&](std::string_view name) {
      return std::ranges::any_of(extensions, [&](const auto &e) {
        return std::string_view(e.extensionName) == name;
      });
    };
    if (!has(VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME))
      continue;
    VkPhysicalDeviceDriverProperties driver{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceDrmPropertiesEXT drm{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};
    drm.pNext = &driver;
    VkPhysicalDeviceProperties2 properties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &drm;
    vkGetPhysicalDeviceProperties2(candidate, &properties);
    const bool same = (drm.hasPrimary && drm.primaryMajor == wantedMajor &&
                       drm.primaryMinor == wantedMinor) ||
                      (drm.hasRender && drm.renderMajor == wantedMajor &&
                       drm.renderMinor == wantedMinor);
    if (!same)
      continue;
    if (properties.properties.apiVersion < VK_API_VERSION_1_3) {
      logCritical("Vulkan: %s lacks Vulkan 1.3.",
                  properties.properties.deviceName);
      return false;
    }
    bool complete = true;
    for (const auto name : kDeviceExtensions)
      if (!has(name)) {
        logCritical("Vulkan: %s lacks %.*s.", properties.properties.deviceName,
                    static_cast<int>(name.size()), name.data());
        complete = false;
      }
    if (!complete)
      return false;
    physical_ = candidate;
    pushConstantSize_ = properties.properties.limits.maxPushConstantsSize;
    logInfo("Vulkan renderer: %s, %s %s", properties.properties.deviceName,
            driver.driverName, driver.driverInfo);
    vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
    std::uint32_t familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &familyCount,
                                             families.data());
    for (std::uint32_t i = 0; i < familyCount; ++i)
      if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
        queueFamily_ = i;
        return true;
      }
    logCritical("Vulkan: no graphics queue.");
    return false;
  }
  logCritical("Vulkan: no Vulkan device for this DRM device.");
  return false;
}

bool Renderer::createDevice() {
  std::uint32_t extensionCount = 0;
  vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extensionCount,
                                       nullptr);
  std::vector<VkExtensionProperties> available(extensionCount);
  vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extensionCount,
                                       available.data());
  const bool globalPriority = std::ranges::any_of(available, [](const auto &e) {
    return std::string_view(e.extensionName) ==
           VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME;
  });
  std::vector<const char *> extensions;
  for (const auto name : kDeviceExtensions)
    extensions.push_back(name.data());
  if (globalPriority)
    extensions.push_back(VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME);

  VkPhysicalDeviceVulkan12Features vulkan12{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  vulkan12.timelineSemaphore = VK_TRUE;
  VkPhysicalDeviceVulkan13Features vulkan13{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  vulkan13.pNext = &vulkan12;
  vulkan13.synchronization2 = VK_TRUE;
  vulkan13.dynamicRendering = VK_TRUE;

  const float priority = 1.0f;
  VkDeviceQueueGlobalPriorityCreateInfoKHR high{
      VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR};
  high.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR;
  VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue.pNext = globalPriority ? &high : nullptr;
  queue.queueFamilyIndex = queueFamily_;
  queue.queueCount = 1;
  queue.pQueuePriorities = &priority;

  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  info.pNext = &vulkan13;
  info.queueCreateInfoCount = 1;
  info.pQueueCreateInfos = &queue;
  info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
  info.ppEnabledExtensionNames = extensions.data();
  VkResult result = vkCreateDevice(physical_, &info, nullptr, &device_);
  if (result == VK_ERROR_NOT_PERMITTED_KHR) {
    // High priority needs privileges the process may not have.
    logInfo("Vulkan: high queue priority was not granted.");
    queue.pNext = nullptr;
    result = vkCreateDevice(physical_, &info, nullptr, &device_);
  }
  if (result != VK_SUCCESS) {
    logCritical("Vulkan: device creation failed (%d).", result);
    return false;
  }
  vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);

  const auto load = [&](auto &proc, const char *name) {
    proc = reinterpret_cast<std::remove_reference_t<decltype(proc)>>(
        vkGetDeviceProcAddr(device_, name));
    return proc != nullptr;
  };
  if (!load(procs_->memoryFdProperties, "vkGetMemoryFdPropertiesKHR") ||
      !load(procs_->getSemaphoreFd, "vkGetSemaphoreFdKHR") ||
      !load(procs_->importSemaphoreFd, "vkImportSemaphoreFdKHR") ||
      !load(procs_->pushDescriptorSet, "vkCmdPushDescriptorSetKHR"))
    return false;
  queryFormats();
  return !textureFormats_.empty();
}

void Renderer::queryFormats() {
  for (const auto &entry : kFormats) {
    VkDrmFormatModifierPropertiesListEXT list{
        VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
    VkFormatProperties2 properties{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
    properties.pNext = &list;
    vkGetPhysicalDeviceFormatProperties2(physical_, entry.format, &properties);
    std::vector<VkDrmFormatModifierPropertiesEXT> modifiers(
        list.drmFormatModifierCount);
    list.pDrmFormatModifierProperties = modifiers.data();
    vkGetPhysicalDeviceFormatProperties2(physical_, entry.format, &properties);

    for (const auto &modifier : modifiers) {
      if (modifier.drmFormatModifierPlaneCount != 1)
        continue;
      const auto importable = [&](VkImageUsageFlags usage) {
        VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifierInfo{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT};
        modifierInfo.drmFormatModifier = modifier.drmFormatModifier;
        modifierInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkPhysicalDeviceExternalImageFormatInfo external{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
        external.pNext = &modifierInfo;
        external.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkPhysicalDeviceImageFormatInfo2 info{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        info.pNext = &external;
        info.format = entry.format;
        info.type = VK_IMAGE_TYPE_2D;
        info.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
        info.usage = usage;
        VkExternalImageFormatProperties externalProperties{
            VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        VkImageFormatProperties2 result{
            VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        result.pNext = &externalProperties;
        return vkGetPhysicalDeviceImageFormatProperties2(
                   physical_, &info, &result) == VK_SUCCESS &&
               (externalProperties.externalMemoryProperties
                    .externalMemoryFeatures &
                VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT);
      };
      const auto features = modifier.drmFormatModifierTilingFeatures;
      if ((features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) &&
          importable(VK_IMAGE_USAGE_SAMPLED_BIT))
        textureFormats_.add(entry.fourcc, modifier.drmFormatModifier);
      if ((features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) &&
          (features & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) &&
          importable(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        renderFormats_.add(entry.fourcc, modifier.drmFormatModifier);
    }
  }
}

bool Renderer::createPipelineObjects() {
  VkDescriptorSetLayoutBinding bindings[2]{};
  for (std::uint32_t i = 0; i < 2; ++i) {
    bindings[i].binding = i;
    bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[i].descriptorCount = 1;
    bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  }
  VkDescriptorSetLayoutCreateInfo setInfo{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  setInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
  setInfo.bindingCount = 2;
  setInfo.pBindings = bindings;
  if (vkCreateDescriptorSetLayout(device_, &setInfo, nullptr, &setLayout_) !=
      VK_SUCCESS)
    return false;

  VkPushConstantRange constants{};
  constants.stageFlags =
      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
  // Effects need more than the 128 bytes every device has.
  static_assert(sizeof(QuadParams) <= 128 && sizeof(EncodeParams) <= 128);
  if (pushConstantSize_ < sizeof(EffectParams))
    pushConstantSize_ = 128;
  else
    pushConstantSize_ = sizeof(EffectParams);
  constants.size = pushConstantSize_;
  VkPipelineLayoutCreateInfo layoutInfo{
      VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layoutInfo.setLayoutCount = 1;
  layoutInfo.pSetLayouts = &setLayout_;
  layoutInfo.pushConstantRangeCount = 1;
  layoutInfo.pPushConstantRanges = &constants;
  if (vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &pipelineLayout_) !=
      VK_SUCCESS)
    return false;

  for (auto [sampler, filter] : {std::pair{&linear_, VK_FILTER_LINEAR},
                                 std::pair{&nearest_, VK_FILTER_NEAREST}}) {
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = info.minFilter = filter;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxLod = 0.25f;
    if (vkCreateSampler(device_, &info, nullptr, sampler) != VK_SUCCESS)
      return false;
  }

  const auto module = [&](VkShaderModule &out, const std::uint32_t *code,
                          std::size_t bytes) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = code;
    return vkCreateShaderModule(device_, &info, nullptr, &out) == VK_SUCCESS;
  };
  if (!module(quadVert_, kQuadVert, sizeof kQuadVert) ||
      !module(textureFrag_, kTextureFrag, sizeof kTextureFrag) ||
      !module(rectFrag_, kRectFrag, sizeof kRectFrag) ||
      !module(fullscreenVert_, kFullscreenVert, sizeof kFullscreenVert) ||
      !module(encodeFrag_, kEncodeFrag, sizeof kEncodeFrag))
    return false;

  VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  poolInfo.queueFamilyIndex = queueFamily_;
  if (vkCreateCommandPool(device_, &poolInfo, nullptr, &commandPool_) !=
      VK_SUCCESS)
    return false;

  VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  semaphore.pNext = &type;
  if (vkCreateSemaphore(device_, &semaphore, nullptr, &timeline_) != VK_SUCCESS)
    return false;
  blank_ = createTexture(1, 1, false);
  return blank_ != nullptr;
}

std::unique_ptr<Effect> Renderer::createEffect(std::string_view source) {
  if (pushConstantSize_ < sizeof(EffectParams))
    return nullptr;
  if (!compiler_)
    compiler_ = shaderc_compiler_initialize();
  using namespace shaders;
  std::string text = "#version 320 es\n";
  for (const auto part :
       {Prelude_glsl, Coverage_glsl, Effect_glsl, source, EffectMain_glsl})
    text += part;
  shaderc_compile_options_t options = shaderc_compile_options_initialize();
  shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan,
                                         shaderc_env_version_vulkan_1_3);
  shaderc_compile_options_set_optimization_level(
      options, shaderc_optimization_level_performance);
  shaderc_compilation_result_t result = shaderc_compile_into_spv(
      compiler_, text.data(), text.size(), shaderc_fragment_shader, "effect",
      "main", options);
  shaderc_compile_options_release(options);
  VkShaderModule module = VK_NULL_HANDLE;
  if (shaderc_result_get_compilation_status(result) ==
      shaderc_compilation_status_success) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = shaderc_result_get_length(result);
    info.pCode = reinterpret_cast<const std::uint32_t *>(
        shaderc_result_get_bytes(result));
    if (vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS)
      module = VK_NULL_HANDLE;
  } else {
    logCritical("Vulkan: effect compilation failed: %s",
                shaderc_result_get_error_message(result));
  }
  shaderc_result_release(result);
  if (!module)
    return nullptr;
  return std::unique_ptr<Effect>(new Effect(*this, module));
}

Effect::~Effect() {
  renderer_.whenDone(
      renderer_.timelinePoint_, [&renderer = renderer_, module = module_] {
        std::erase_if(renderer.pipelines_, [&](const auto &entry) {
          if (entry.first.effect != module)
            return false;
          vkDestroyPipeline(renderer.device_, entry.second, nullptr);
          return true;
        });
        vkDestroyShaderModule(renderer.device_, module, nullptr);
      });
}

VkPipeline Renderer::pipeline(const PipelineKey &key) {
  if (const auto found = pipelines_.find(key); found != pipelines_.end())
    return found->second;

  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = stages[1].sType =
      VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[0].pName = stages[1].pName = "main";
  switch (key.program) {
  case Program::Texture:
    stages[0].module = quadVert_;
    stages[1].module = textureFrag_;
    break;
  case Program::Rect:
    stages[0].module = quadVert_;
    stages[1].module = rectFrag_;
    break;
  case Program::Encode:
    stages[0].module = fullscreenVert_;
    stages[1].module = encodeFrag_;
    break;
  case Program::Effect:
    stages[0].module = quadVert_;
    stages[1].module = key.effect;
    break;
  }

  VkPipelineVertexInputStateCreateInfo vertexInput{
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo assembly{
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  VkPipelineViewportStateCreateInfo viewport{
      VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.polygonMode = VK_POLYGON_MODE_FILL;
  raster.cullMode = VK_CULL_MODE_NONE;
  raster.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo multisample{
      VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState attachment{};
  attachment.blendEnable = key.blend;
  attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
  attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  attachment.colorBlendOp = VK_BLEND_OP_ADD;
  attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  attachment.alphaBlendOp = VK_BLEND_OP_ADD;
  attachment.colorWriteMask =
      VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo blend{
      VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = 1;
  blend.pAttachments = &attachment;
  const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT,
                                          VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{
      VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamicStates;
  VkPipelineRenderingCreateInfo rendering{
      VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachmentFormats = &key.format;

  VkGraphicsPipelineCreateInfo info{
      VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  info.pNext = &rendering;
  info.stageCount = 2;
  info.pStages = stages;
  info.pVertexInputState = &vertexInput;
  info.pInputAssemblyState = &assembly;
  info.pViewportState = &viewport;
  info.pRasterizationState = &raster;
  info.pMultisampleState = &multisample;
  info.pColorBlendState = &blend;
  info.pDynamicState = &dynamic;
  info.layout = pipelineLayout_;
  VkPipeline pipeline = VK_NULL_HANDLE;
  if (vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr,
                                &pipeline) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  pipelines_.emplace(key, pipeline);
  return pipeline;
}

Renderer::~Renderer() {
  if (device_) {
    vkDeviceWaitIdle(device_);
    blank_.reset();
    imported_.clear();
    targets_.clear();
    for (auto &pending : pending_)
      pending.release();
    pending_.clear();
    for (auto &[key, pipeline] : pipelines_)
      vkDestroyPipeline(device_, pipeline, nullptr);
    for (VkShaderModule module :
         {quadVert_, textureFrag_, rectFrag_, fullscreenVert_, encodeFrag_})
      vkDestroyShaderModule(device_, module, nullptr);
    vkDestroySampler(device_, linear_, nullptr);
    vkDestroySampler(device_, nearest_, nullptr);
    vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
    vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
    vkDestroySemaphore(device_, timeline_, nullptr);
    vkDestroyCommandPool(device_, commandPool_, nullptr);
    vkDestroyDevice(device_, nullptr);
  }
  if (compiler_)
    shaderc_compiler_release(compiler_);
  if (messenger_)
    procs_->destroyMessenger(instance_, messenger_, nullptr);
  if (instance_)
    vkDestroyInstance(instance_, nullptr);
}

// ---------------------------------------------------------------------------
// Resources

int Renderer::memoryType(std::uint32_t bits,
                         VkMemoryPropertyFlags flags) const {
  for (std::uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
    if ((bits & (1u << i)) &&
        (memory_.memoryTypes[i].propertyFlags & flags) == flags)
      return static_cast<int>(i);
  return -1;
}

std::shared_ptr<Texture> Renderer::importDmabuf(const gfx::Dmabuf &dmabuf,
                                                VkImageUsageFlags usage) {
  const auto *entry = formatEntry(dmabuf.format);
  if (!entry || dmabuf.planeCount != 1 ||
      dmabuf.modifier == DRM_FORMAT_MOD_INVALID)
    return nullptr;
  std::shared_ptr<Texture> texture(
      new Texture(*this, dmabuf.width, dmabuf.height, !entry->opaque));
  if (!dmabuf.duplicate(texture->dmabuf_))
    return nullptr;
  texture->format_ = entry->format;
  texture->foreign_ = true;

  VkSubresourceLayout plane{};
  plane.offset = dmabuf.planes[0].offset;
  plane.rowPitch = dmabuf.planes[0].stride;
  VkImageDrmFormatModifierExplicitCreateInfoEXT modifier{
      VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT};
  modifier.drmFormatModifier = dmabuf.modifier;
  modifier.drmFormatModifierPlaneCount = 1;
  modifier.pPlaneLayouts = &plane;
  VkExternalMemoryImageCreateInfo external{
      VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  external.pNext = &modifier;
  external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.pNext = &external;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = entry->format;
  info.extent = {static_cast<std::uint32_t>(dmabuf.width),
                 static_cast<std::uint32_t>(dmabuf.height), 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
  info.usage = usage;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (vkCreateImage(device_, &info, nullptr, &texture->image_) != VK_SUCCESS)
    return nullptr;

  UniqueFd fd = dmabuf.planes[0].fd.duplicate();
  VkMemoryFdPropertiesKHR fdProperties{
      VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  if (!fd || procs_->memoryFdProperties(
                 device_, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
                 fd.get(), &fdProperties) != VK_SUCCESS)
    return nullptr;
  VkMemoryRequirements requirements;
  vkGetImageMemoryRequirements(device_, texture->image_, &requirements);
  const int type =
      memoryType(requirements.memoryTypeBits & fdProperties.memoryTypeBits, 0);
  if (type < 0)
    return nullptr;
  VkMemoryDedicatedAllocateInfo dedicated{
      VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
  dedicated.image = texture->image_;
  VkImportMemoryFdInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
  import.pNext = &dedicated;
  import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
  import.fd = fd.get();
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.pNext = &import;
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = static_cast<std::uint32_t>(type);
  if (vkAllocateMemory(device_, &allocate, nullptr, &texture->memory_) !=
      VK_SUCCESS)
    return nullptr;
  fd.release(); // the memory owns it
  if (vkBindImageMemory(device_, texture->image_, texture->memory_, 0) !=
      VK_SUCCESS)
    return nullptr;

  VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view.image = texture->image_;
  view.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view.format = entry->format;
  view.components.a =
      entry->opaque ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_IDENTITY;
  view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (vkCreateImageView(device_, &view, nullptr, &texture->view_) != VK_SUCCESS)
    return nullptr;
  return texture;
}

bool Renderer::createImage(Texture &texture, VkFormat format,
                           VkImageUsageFlags usage) {
  texture.format_ = format;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {static_cast<std::uint32_t>(texture.width_),
                 static_cast<std::uint32_t>(texture.height_), 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = usage;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (vkCreateImage(device_, &info, nullptr, &texture.image_) != VK_SUCCESS)
    return false;
  VkMemoryRequirements requirements;
  vkGetImageMemoryRequirements(device_, texture.image_, &requirements);
  const int type = memoryType(requirements.memoryTypeBits,
                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (type < 0)
    return false;
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = static_cast<std::uint32_t>(type);
  if (vkAllocateMemory(device_, &allocate, nullptr, &texture.memory_) !=
          VK_SUCCESS ||
      vkBindImageMemory(device_, texture.image_, texture.memory_, 0) !=
          VK_SUCCESS)
    return false;
  VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view.image = texture.image_;
  view.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view.format = format;
  view.components.a =
      texture.alpha_ ? VK_COMPONENT_SWIZZLE_IDENTITY : VK_COMPONENT_SWIZZLE_ONE;
  view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  return vkCreateImageView(device_, &view, nullptr, &texture.view_) ==
         VK_SUCCESS;
}

Texture::~Texture() {
  auto &renderer = renderer_;
  renderer.whenDone(renderer.timelinePoint_,
                    [device = renderer.device_, view = view_, image = image_,
                     memory = memory_] {
                      vkDestroyImageView(device, view, nullptr);
                      vkDestroyImage(device, image, nullptr);
                      vkFreeMemory(device, memory, nullptr);
                    });
}

Renderer::Staging Renderer::createStaging(VkDeviceSize size, bool readback) {
  Staging staging;
  VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  info.size = size;
  info.usage = readback ? VK_BUFFER_USAGE_TRANSFER_DST_BIT
                        : VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (vkCreateBuffer(device_, &info, nullptr, &staging.buffer) != VK_SUCCESS)
    return {};
  VkMemoryRequirements requirements;
  vkGetBufferMemoryRequirements(device_, staging.buffer, &requirements);
  const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  int type = readback ? memoryType(requirements.memoryTypeBits,
                                   visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
                      : -1;
  if (type < 0)
    type = memoryType(requirements.memoryTypeBits, visible);
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = static_cast<std::uint32_t>(type);
  if (type < 0 ||
      vkAllocateMemory(device_, &allocate, nullptr, &staging.memory) !=
          VK_SUCCESS ||
      vkBindBufferMemory(device_, staging.buffer, staging.memory, 0) !=
          VK_SUCCESS ||
      vkMapMemory(device_, staging.memory, 0, VK_WHOLE_SIZE, 0,
                  &staging.mapped) != VK_SUCCESS) {
    destroyStaging(staging);
    return {};
  }
  return staging;
}

void Renderer::destroyStaging(const Staging &staging) {
  vkDestroyBuffer(device_, staging.buffer, nullptr);
  vkFreeMemory(device_, staging.memory, nullptr);
}

std::shared_ptr<Texture>
Renderer::texture(const std::shared_ptr<gfx::Buffer> &buffer) {
  if (const auto found = imported_.find(buffer.get()); found != imported_.end())
    return found->second.texture;
  std::shared_ptr<Texture> texture;
  if (const auto *dmabuf = buffer->dmabuf()) {
    if (!textureFormats_.contains(dmabuf->format, dmabuf->modifier))
      return nullptr;
    texture = importDmabuf(*dmabuf, VK_IMAGE_USAGE_SAMPLED_BIT);
  } else if (const auto pixels = buffer->beginAccess()) {
    const auto *entry = formatEntry(pixels->format);
    buffer->endAccess();
    if (!entry)
      return nullptr;
    texture.reset(
        new Texture(*this, buffer->width(), buffer->height(), !entry->opaque));
    if (!createImage(*texture, entry->format,
                     VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !upload(*texture, *buffer,
                Region(Rect(0, 0, buffer->width(), buffer->height()))))
      return nullptr;
  }
  if (!texture)
    return nullptr;
  auto &entry = imported_[buffer.get()];
  entry.texture = texture;
  entry.destroyed = buffer->destroying.connect(
      [this, key = buffer.get()] { imported_.erase(key); });
  return texture;
}

bool Renderer::upload(Texture &texture, gfx::Buffer &buffer,
                      const Region &damage) {
  if (texture.foreign_)
    return false;
  const auto pixels = buffer.beginAccess();
  if (!pixels)
    return false;
  const auto *info = gfx::formatInfo(pixels->format);
  Region clipped = damage;
  clipped.intersect(Rect(0, 0, buffer.width(), buffer.height()));
  const auto boxes = clipped.boxes();
  if (!info || boxes.empty()) {
    buffer.endAccess();
    return info != nullptr;
  }
  VkDeviceSize size = 0;
  for (const auto &box : boxes)
    size += static_cast<VkDeviceSize>(box.x2 - box.x1) *
            static_cast<VkDeviceSize>(box.y2 - box.y1) * info->bytesPerPixel;
  const Staging staging = createStaging(size, false);
  if (!staging.buffer) {
    buffer.endAccess();
    return false;
  }
  std::vector<VkBufferImageCopy> copies;
  VkDeviceSize offset = 0;
  auto *to = static_cast<std::uint8_t *>(staging.mapped);
  const auto *from = static_cast<const std::uint8_t *>(pixels->data);
  for (const auto &box : boxes) {
    const auto rowBytes =
        static_cast<std::size_t>(box.x2 - box.x1) * info->bytesPerPixel;
    for (int y = box.y1; y < box.y2; ++y)
      std::memcpy(to + offset + static_cast<std::size_t>(y - box.y1) * rowBytes,
                  from + static_cast<std::size_t>(y) * pixels->stride +
                      static_cast<std::size_t>(box.x1) * info->bytesPerPixel,
                  rowBytes);
    VkBufferImageCopy copy{};
    copy.bufferOffset = offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {box.x1, box.y1, 0};
    copy.imageExtent = {static_cast<std::uint32_t>(box.x2 - box.x1),
                        static_cast<std::uint32_t>(box.y2 - box.y1), 1};
    copies.push_back(copy);
    offset += rowBytes * static_cast<std::size_t>(box.y2 - box.y1);
  }
  buffer.endAccess();

  VkCommandBuffer commands = commandBuffer();
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(commands, &begin);
  recordBarrier(commands, imageBarrier(texture.image_, texture.layout_,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL));
  vkCmdCopyBufferToImage(commands, staging.buffer, texture.image_,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         static_cast<std::uint32_t>(copies.size()),
                         copies.data());
  recordBarrier(commands,
                imageBarrier(texture.image_,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  vkEndCommandBuffer(commands);
  texture.layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const auto point = submit({commands}, {}, nullptr);
  whenDone(point, [this, staging, commands] {
    destroyStaging(staging);
    freeCommandBuffers_.push_back(commands);
  });
  return true;
}

std::unique_ptr<Texture> Renderer::createTexture(int width, int height,
                                                 bool highPrecision) {
  if (width <= 0 || height <= 0)
    return nullptr;
  std::unique_ptr<Texture> texture(new Texture(*this, width, height, true));
  if (!createImage(*texture,
                   highPrecision ? VK_FORMAT_R16G16B16A16_SFLOAT
                                 : VK_FORMAT_R8G8B8A8_UNORM,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                       VK_IMAGE_USAGE_SAMPLED_BIT |
                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
    return nullptr;
  return texture;
}

// ---------------------------------------------------------------------------
// Submission

VkCommandBuffer Renderer::commandBuffer() {
  collect();
  if (!freeCommandBuffers_.empty()) {
    VkCommandBuffer commands = freeCommandBuffers_.back();
    freeCommandBuffers_.pop_back();
    return commands;
  }
  VkCommandBufferAllocateInfo info{
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  info.commandPool = commandPool_;
  info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  info.commandBufferCount = 1;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  vkAllocateCommandBuffers(device_, &info, &commands);
  return commands;
}

std::uint64_t Renderer::submit(std::initializer_list<VkCommandBuffer> buffers,
                               std::vector<UniqueFd> waits,
                               UniqueFd *exportFence) {
  std::vector<VkSemaphoreSubmitInfo> waitInfos;
  std::vector<VkSemaphore> semaphores;
  for (auto &fd : waits) {
    if (!fd)
      continue;
    VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    if (vkCreateSemaphore(device_, &create, nullptr, &semaphore) != VK_SUCCESS)
      continue;
    VkImportSemaphoreFdInfoKHR import{
        VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
    import.semaphore = semaphore;
    import.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
    import.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    import.fd = fd.get();
    if (procs_->importSemaphoreFd(device_, &import) != VK_SUCCESS) {
      vkDestroySemaphore(device_, semaphore, nullptr);
      continue;
    }
    fd.release(); // the semaphore owns it
    semaphores.push_back(semaphore);
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = semaphore;
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    waitInfos.push_back(wait);
  }

  std::vector<VkSemaphoreSubmitInfo> signals;
  VkSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  timeline.semaphore = timeline_;
  timeline.value = ++timelinePoint_;
  timeline.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  signals.push_back(timeline);
  VkSemaphore exported = VK_NULL_HANDLE;
  if (exportFence) {
    VkExportSemaphoreCreateInfo exportInfo{
        VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    exportInfo.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    create.pNext = &exportInfo;
    if (vkCreateSemaphore(device_, &create, nullptr, &exported) == VK_SUCCESS) {
      VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
      signal.semaphore = exported;
      signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      signals.push_back(signal);
      semaphores.push_back(exported);
    }
  }

  std::vector<VkCommandBufferSubmitInfo> commandInfos;
  for (VkCommandBuffer commands : buffers) {
    VkCommandBufferSubmitInfo info{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    info.commandBuffer = commands;
    commandInfos.push_back(info);
  }
  VkSubmitInfo2 submission{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  submission.waitSemaphoreInfoCount =
      static_cast<std::uint32_t>(waitInfos.size());
  submission.pWaitSemaphoreInfos = waitInfos.data();
  submission.commandBufferInfoCount =
      static_cast<std::uint32_t>(commandInfos.size());
  submission.pCommandBufferInfos = commandInfos.data();
  submission.signalSemaphoreInfoCount =
      static_cast<std::uint32_t>(signals.size());
  submission.pSignalSemaphoreInfos = signals.data();
  if (vkQueueSubmit2(queue_, 1, &submission, VK_NULL_HANDLE) != VK_SUCCESS)
    logWarning("Vulkan: queue submission failed.");

  if (exportFence && exported) {
    VkSemaphoreGetFdInfoKHR get{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
    get.semaphore = exported;
    get.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    int fd = -1;
    if (procs_->getSemaphoreFd(device_, &get, &fd) == VK_SUCCESS)
      exportFence->reset(fd);
  }
  if (!semaphores.empty())
    whenDone(timelinePoint_, [device = device_, semaphores] {
      for (VkSemaphore semaphore : semaphores)
        vkDestroySemaphore(device, semaphore, nullptr);
    });
  return timelinePoint_;
}

void Renderer::whenDone(std::uint64_t point, std::function<void()> release) {
  pending_.push_back({point, std::move(release)});
}

void Renderer::collect() {
  std::uint64_t done = 0;
  vkGetSemaphoreCounterValue(device_, timeline_, &done);
  std::vector<std::function<void()>> ready;
  std::erase_if(pending_, [&](Pending &pending) {
    if (pending.point > done)
      return false;
    ready.push_back(std::move(pending.release));
    return true;
  });
  for (auto &release : ready)
    release();
}

void Renderer::waitIdle(std::uint64_t point) {
  VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
  wait.semaphoreCount = 1;
  wait.pSemaphores = &timeline_;
  wait.pValues = &point;
  vkWaitSemaphores(device_, &wait, UINT64_MAX);
  collect();
}

Texture *Renderer::targetFor(const gfx::BufferLock &target) {
  auto *buffer = target.get();
  if (const auto found = targets_.find(buffer); found != targets_.end())
    return found->second.texture.get();
  const auto *dmabuf = buffer->dmabuf();
  if (!dmabuf || !renderFormats_.contains(dmabuf->format, dmabuf->modifier))
    return nullptr;
  auto texture = importDmabuf(*dmabuf, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  if (!texture)
    return nullptr;
  auto &entry = targets_[buffer];
  entry.texture = std::move(texture);
  entry.destroyed =
      buffer->destroying.connect([this, buffer] { targets_.erase(buffer); });
  return entry.texture.get();
}

Pass Renderer::begin(const gfx::BufferLock &target, const Region &damage) {
  return Pass(*this, target ? targetFor(target) : nullptr, damage);
}

Pass Renderer::begin(Texture &target, const Region &damage) {
  return Pass(*this, target.foreign_ ? nullptr : &target, damage);
}

// ---------------------------------------------------------------------------
// Pass

Pass::Pass(Renderer &renderer, Texture *target, const Region &damage)
    : renderer_(&renderer), target_(target) {
  if (!target_)
    return;
  width_ = target_->width_;
  height_ = target_->height_;
  projection_ = Mat3::projection(width_, height_);
  Region clipped = damage;
  clipped.intersect(Rect(0, 0, width_, height_));
  for (const auto &box : clipped.boxes())
    damage_.emplace_back(box.x1, box.y1, box.x2 - box.x1, box.y2 - box.y1);
  startRecording();
  if (target_->foreign_) {
    auto barrier =
        imageBarrier(target_->image_,
                     target_->transitioned_ ? VK_IMAGE_LAYOUT_GENERAL
                                            : VK_IMAGE_LAYOUT_PREINITIALIZED,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    barrier.dstQueueFamilyIndex = renderer.queueFamily_;
    recordBarrier(pre_, barrier);
    waits_.push_back(target_->dmabuf_.exportSyncFile(true));
  } else {
    recordBarrier(pre_, imageBarrier(target_->image_, target_->layout_,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
    target_->layout_ = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  }
}

Pass::Pass(Pass &&other) noexcept
    : renderer_(other.renderer_),
      target_(std::exchange(other.target_, nullptr)), width_(other.width_),
      height_(other.height_), damage_(std::move(other.damage_)),
      clip_(other.clip_), projection_(other.projection_), pre_(other.pre_),
      main_(other.main_), rendering_(other.rendering_),
      sampled_(std::move(other.sampled_)), waits_(std::move(other.waits_)) {}

Pass::~Pass() {
  if (target_)
    submit();
}

void Pass::startRecording() {
  pre_ = renderer_->commandBuffer();
  main_ = renderer_->commandBuffer();
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(pre_, &begin);
  vkBeginCommandBuffer(main_, &begin);
  rendering_ = false;
}

void Pass::beginRendering() {
  if (rendering_)
    return;
  VkRenderingAttachmentInfo attachment{
      VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  attachment.imageView = target_->view_;
  attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
  info.renderArea = {{0, 0},
                     {static_cast<std::uint32_t>(width_),
                      static_cast<std::uint32_t>(height_)}};
  info.layerCount = 1;
  info.colorAttachmentCount = 1;
  info.pColorAttachments = &attachment;
  vkCmdBeginRendering(main_, &info);
  const VkViewport viewport{
      0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
  vkCmdSetViewport(main_, 0, 1, &viewport);
  rendering_ = true;
}

void Pass::endRendering() {
  if (!rendering_)
    return;
  vkCmdEndRendering(main_);
  rendering_ = false;
}

void Pass::use(Texture &texture) {
  if (texture.foreign_) {
    if (std::ranges::find(sampled_, &texture) != sampled_.end())
      return;
    auto barrier =
        imageBarrier(texture.image_,
                     texture.transitioned_ ? VK_IMAGE_LAYOUT_GENERAL
                                           : VK_IMAGE_LAYOUT_PREINITIALIZED,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    barrier.dstQueueFamilyIndex = renderer_->queueFamily_;
    recordBarrier(pre_, barrier);
    sampled_.push_back(&texture);
    waits_.push_back(texture.dmabuf_.exportSyncFile(false));
  } else if (texture.layout_ != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
    recordBarrier(pre_, imageBarrier(texture.image_, texture.layout_,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
    texture.layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
}

void Pass::forEachDamage(const Mat3 &transform, auto &&draw) {
  const Rect bounds =
      clip_ ? quadBounds(transform).intersected(*clip_) : quadBounds(transform);
  for (const auto &rect : damage_) {
    const Rect visible = rect.intersected(bounds);
    if (visible.isEmpty())
      continue;
    const VkRect2D scissor{{visible.x(), visible.y()},
                           {static_cast<std::uint32_t>(visible.width()),
                            static_cast<std::uint32_t>(visible.height())}};
    vkCmdSetScissor(main_, 0, 1, &scissor);
    draw();
  }
}

void Pass::waitFor(UniqueFd syncFile) { waits_.push_back(std::move(syncFile)); }

void Pass::clear(const Color &color) {
  if (damage_.empty())
    return;
  beginRendering();
  VkClearAttachment attachment{};
  attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  attachment.clearValue.color = {{color.r, color.g, color.b, color.a}};
  std::vector<VkClearRect> rects;
  for (const auto &rect : damage_)
    rects.push_back({{{rect.x(), rect.y()},
                      {static_cast<std::uint32_t>(rect.width()),
                       static_cast<std::uint32_t>(rect.height())}},
                     0,
                     1});
  vkCmdClearAttachments(main_, 1, &attachment,
                        static_cast<std::uint32_t>(rects.size()), rects.data());
}

void Pass::drawTexture(Texture &texture, const TextureDraw &draw) {
  use(texture);
  beginRendering();
  const QuadParams params =
      textureParams(projection_, draw, texture.width_, texture.height_);
  const bool blend =
      texture.alpha_ || draw.opacity < 1 || rounded(draw.quad.radii);
  vkCmdBindPipeline(main_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                    renderer_->pipeline(
                        {Renderer::Program::Texture, target_->format_, blend}));
  VkDescriptorImageInfo image{};
  image.sampler =
      draw.filter == Filter::Linear ? renderer_->linear_ : renderer_->nearest_;
  image.imageView = texture.view_;
  image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstBinding = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  write.pImageInfo = &image;
  renderer_->procs_->pushDescriptorSet(main_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                       renderer_->pipelineLayout_, 0, 1,
                                       &write);
  vkCmdPushConstants(main_, renderer_->pipelineLayout_,
                     VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                     0, sizeof params, &params);
  forEachDamage(draw.quad.transform, [this] { vkCmdDraw(main_, 4, 1, 0, 0); });
}

void Pass::drawEffect(Effect &effect, Texture *image, Texture *image1,
                      const EffectDraw &draw) {
  Texture &first = image ? *image : *renderer_->blank_;
  Texture &second = image1 ? *image1 : *renderer_->blank_;
  use(first);
  use(second);
  beginRendering();
  const EffectParams params =
      effectParams(projection_, draw, first.width_, first.height_);
  vkCmdBindPipeline(
      main_, VK_PIPELINE_BIND_POINT_GRAPHICS,
      renderer_->pipeline({Renderer::Program::Effect, target_->format_,
                           draw.blend, effect.module_}));
  VkDescriptorImageInfo images[2]{};
  images[0].sampler =
      draw.filter == Filter::Linear ? renderer_->linear_ : renderer_->nearest_;
  images[0].imageView = first.view_;
  images[1].sampler = renderer_->linear_;
  images[1].imageView = second.view_;
  VkWriteDescriptorSet writes[2]{};
  for (std::uint32_t i = 0; i < 2; ++i) {
    images[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[i].dstBinding = i;
    writes[i].descriptorCount = 1;
    writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[i].pImageInfo = &images[i];
  }
  renderer_->procs_->pushDescriptorSet(main_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                       renderer_->pipelineLayout_, 0, 2,
                                       writes);
  vkCmdPushConstants(main_, renderer_->pipelineLayout_,
                     VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                     0, sizeof params, &params);
  forEachDamage(draw.quad.transform, [this] { vkCmdDraw(main_, 4, 1, 0, 0); });
}

void Pass::drawRect(const RectDraw &draw) {
  beginRendering();
  const QuadParams params = rectParams(projection_, draw);
  const bool blend = draw.color.a < 1 || rounded(draw.quad.radii);
  vkCmdBindPipeline(
      main_, VK_PIPELINE_BIND_POINT_GRAPHICS,
      renderer_->pipeline({Renderer::Program::Rect, target_->format_, blend}));
  vkCmdPushConstants(main_, renderer_->pipelineLayout_,
                     VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                     0, sizeof params, &params);
  forEachDamage(draw.quad.transform, [this] { vkCmdDraw(main_, 4, 1, 0, 0); });
}

void Pass::encode(Texture &linear, const Encoding &encoding) {
  use(linear);
  beginRendering();
  const EncodeParams params = encodeParams(encoding);
  vkCmdBindPipeline(main_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                    renderer_->pipeline(
                        {Renderer::Program::Encode, target_->format_, false}));
  VkDescriptorImageInfo image{};
  image.sampler = renderer_->nearest_;
  image.imageView = linear.view_;
  image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstBinding = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  write.pImageInfo = &image;
  renderer_->procs_->pushDescriptorSet(main_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                       renderer_->pipelineLayout_, 0, 1,
                                       &write);
  vkCmdPushConstants(main_, renderer_->pipelineLayout_,
                     VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                     0, sizeof params, &params);
  forEachDamage(
      Mat3::scale(static_cast<float>(width_), static_cast<float>(height_)),
      [this] { vkCmdDraw(main_, 4, 1, 0, 0); });
}

bool Pass::read(const Rect &rect, gfx::MemoryBuffer &into) {
  if (!target_ || rect.isEmpty() || rect.width() > into.width() ||
      rect.height() > into.height() ||
      !Rect(0, 0, width_, height_).contains(rect))
    return false;
  const auto pixels = into.beginAccess();
  if (!pixels || pixels->format != DRM_FORMAT_ABGR8888)
    return false;
  const int texel = bytesPerTexel(target_->format_);
  const auto size = static_cast<VkDeviceSize>(rect.width()) *
                    static_cast<VkDeviceSize>(rect.height()) *
                    static_cast<VkDeviceSize>(texel);
  const auto staging = renderer_->createStaging(size, true);
  if (!staging.buffer)
    return false;

  endRendering();
  recordBarrier(main_, imageBarrier(target_->image_,
                                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
  VkBufferImageCopy copy{};
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copy.imageOffset = {rect.x(), rect.y(), 0};
  copy.imageExtent = {static_cast<std::uint32_t>(rect.width()),
                      static_cast<std::uint32_t>(rect.height()), 1};
  vkCmdCopyImageToBuffer(main_, target_->image_,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.buffer,
                         1, &copy);
  recordBarrier(main_, imageBarrier(target_->image_,
                                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
  flush(false);
  renderer_->waitIdle(renderer_->timelinePoint_);

  const auto *from = static_cast<const std::uint8_t *>(staging.mapped);
  for (int y = 0; y < rect.height(); ++y)
    for (int x = 0; x < rect.width(); ++x) {
      auto rgba = unpack(
          target_->format_,
          from + (static_cast<std::size_t>(y) * rect.width() + x) * texel);
      if (!target_->alpha_)
        rgba[3] = 255;
      std::memcpy(into.data() + y * into.stride() + x * 4, rgba.data(), 4);
    }
  renderer_->destroyStaging(staging);
  startRecording();
  return true;
}

UniqueFd Pass::flush(bool release) {
  endRendering();
  if (release) {
    if (target_->foreign_) {
      auto barrier = imageBarrier(target_->image_,
                                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                  VK_IMAGE_LAYOUT_GENERAL);
      barrier.srcQueueFamilyIndex = renderer_->queueFamily_;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
      recordBarrier(main_, barrier);
      target_->transitioned_ = true;
    } else {
      recordBarrier(main_,
                    imageBarrier(target_->image_,
                                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
      target_->layout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    for (Texture *texture : sampled_) {
      auto barrier = imageBarrier(texture->image_,
                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                  VK_IMAGE_LAYOUT_GENERAL);
      barrier.srcQueueFamilyIndex = renderer_->queueFamily_;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
      recordBarrier(main_, barrier);
      texture->transitioned_ = true;
    }
  }
  vkEndCommandBuffer(pre_);
  vkEndCommandBuffer(main_);
  UniqueFd fence;
  const auto point = renderer_->submit({pre_, main_}, std::move(waits_),
                                       release ? &fence : nullptr);
  waits_.clear();
  renderer_->whenDone(point, [renderer = renderer_, pre = pre_, main = main_] {
    renderer->freeCommandBuffers_.push_back(pre);
    renderer->freeCommandBuffers_.push_back(main);
  });
  pre_ = main_ = VK_NULL_HANDLE;
  if (release && fence) {
    // Implicitly synchronized users of these dmabufs wait for this pass.
    if (target_->foreign_)
      target_->dmabuf_.importSyncFile(fence.get(), true);
    for (Texture *texture : sampled_)
      texture->dmabuf_.importSyncFile(fence.get(), false);
  }
  if (release)
    sampled_.clear();
  return fence;
}

UniqueFd Pass::submit() {
  if (!target_)
    return {};
  UniqueFd fence = flush(true);
  target_ = nullptr;
  return fence;
}

} // namespace kwx::render::vulkan
