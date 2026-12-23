#include "tessera/gpu/vulkan.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#if defined(_WIN32)
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "range_allocator.h"
#include "shaders/map_spirv.h"

namespace tessera::gpu
{
namespace
{
#define TESSERA_INSTANCE_FUNCTIONS(X)                                                                                                                                                                                      \
  X(vkDestroyInstance)                                                                                                                                                                                                     \
  X(vkEnumeratePhysicalDevices)                                                                                                                                                                                            \
  X(vkGetPhysicalDeviceFeatures)                                                                                                                                                                                           \
  X(vkGetPhysicalDeviceProperties)                                                                                                                                                                                         \
  X(vkGetPhysicalDeviceMemoryProperties)                                                                                                                                                                                   \
  X(vkGetPhysicalDeviceQueueFamilyProperties)                                                                                                                                                                              \
  X(vkEnumerateDeviceExtensionProperties)                                                                                                                                                                                  \
  X(vkCreateDevice)                                                                                                                                                                                                        \
  X(vkGetDeviceProcAddr)

#define TESSERA_DEVICE_FUNCTIONS(X)                                                                                                                                                                                        \
  X(vkDestroyDevice)                                                                                                                                                                                                       \
  X(vkDeviceWaitIdle)                                                                                                                                                                                                      \
  X(vkGetDeviceQueue)                                                                                                                                                                                                      \
  X(vkQueueSubmit)                                                                                                                                                                                                         \
  X(vkAllocateMemory)                                                                                                                                                                                                      \
  X(vkFreeMemory)                                                                                                                                                                                                          \
  X(vkMapMemory)                                                                                                                                                                                                           \
  X(vkCreateBuffer)                                                                                                                                                                                                        \
  X(vkDestroyBuffer)                                                                                                                                                                                                       \
  X(vkGetBufferMemoryRequirements)                                                                                                                                                                                         \
  X(vkBindBufferMemory)                                                                                                                                                                                                    \
  X(vkCreateImage)                                                                                                                                                                                                         \
  X(vkDestroyImage)                                                                                                                                                                                                        \
  X(vkGetImageMemoryRequirements)                                                                                                                                                                                          \
  X(vkBindImageMemory)                                                                                                                                                                                                     \
  X(vkCreateImageView)                                                                                                                                                                                                     \
  X(vkDestroyImageView)                                                                                                                                                                                                    \
  X(vkCreateSampler)                                                                                                                                                                                                       \
  X(vkDestroySampler)                                                                                                                                                                                                      \
  X(vkCreateRenderPass)                                                                                                                                                                                                    \
  X(vkDestroyRenderPass)                                                                                                                                                                                                   \
  X(vkCreateFramebuffer)                                                                                                                                                                                                   \
  X(vkDestroyFramebuffer)                                                                                                                                                                                                  \
  X(vkCreateShaderModule)                                                                                                                                                                                                  \
  X(vkDestroyShaderModule)                                                                                                                                                                                                 \
  X(vkCreateDescriptorSetLayout)                                                                                                                                                                                           \
  X(vkDestroyDescriptorSetLayout)                                                                                                                                                                                          \
  X(vkCreateDescriptorPool)                                                                                                                                                                                                \
  X(vkDestroyDescriptorPool)                                                                                                                                                                                               \
  X(vkAllocateDescriptorSets)                                                                                                                                                                                              \
  X(vkFreeDescriptorSets)                                                                                                                                                                                                  \
  X(vkUpdateDescriptorSets)                                                                                                                                                                                                \
  X(vkCreatePipelineLayout)                                                                                                                                                                                                \
  X(vkDestroyPipelineLayout)                                                                                                                                                                                               \
  X(vkCreateGraphicsPipelines)                                                                                                                                                                                             \
  X(vkDestroyPipeline)                                                                                                                                                                                                     \
  X(vkCreateCommandPool)                                                                                                                                                                                                   \
  X(vkDestroyCommandPool)                                                                                                                                                                                                  \
  X(vkResetCommandPool)                                                                                                                                                                                                    \
  X(vkAllocateCommandBuffers)                                                                                                                                                                                              \
  X(vkBeginCommandBuffer)                                                                                                                                                                                                  \
  X(vkEndCommandBuffer)                                                                                                                                                                                                    \
  X(vkCreateFence)                                                                                                                                                                                                         \
  X(vkDestroyFence)                                                                                                                                                                                                        \
  X(vkResetFences)                                                                                                                                                                                                         \
  X(vkWaitForFences)                                                                                                                                                                                                       \
  X(vkCmdPipelineBarrier)                                                                                                                                                                                                  \
  X(vkCmdCopyBuffer)                                                                                                                                                                                                       \
  X(vkCmdCopyBufferToImage)                                                                                                                                                                                                \
  X(vkCmdCopyImageToBuffer)                                                                                                                                                                                                \
  X(vkCmdClearColorImage)                                                                                                                                                                                                  \
  X(vkCmdBeginRenderPass)                                                                                                                                                                                                  \
  X(vkCmdEndRenderPass)                                                                                                                                                                                                    \
  X(vkCmdBindPipeline)                                                                                                                                                                                                     \
  X(vkCmdBindDescriptorSets)                                                                                                                                                                                               \
  X(vkCmdBindVertexBuffers)                                                                                                                                                                                                \
  X(vkCmdBindIndexBuffer)                                                                                                                                                                                                  \
  X(vkCmdPushConstants)                                                                                                                                                                                                    \
  X(vkCmdSetViewport)                                                                                                                                                                                                      \
  X(vkCmdSetScissor)                                                                                                                                                                                                       \
  X(vkCreateQueryPool)                                                                                                                                                                                                     \
  X(vkDestroyQueryPool)                                                                                                                                                                                                    \
  X(vkGetQueryPoolResults)                                                                                                                                                                                                 \
  X(vkCmdResetQueryPool)                                                                                                                                                                                                   \
  X(vkCmdWriteTimestamp)                                                                                                                                                                                                   \
  X(vkCmdBeginQuery)                                                                                                                                                                                                       \
  X(vkCmdEndQuery)                                                                                                                                                                                                         \
  X(vkCmdDraw)                                                                                                                                                                                                             \
  X(vkCmdDrawIndexed)

constexpr VkFormat target_format = VK_FORMAT_R8G8B8A8_SRGB;
constexpr VkSampleCountFlagBits target_samples = VK_SAMPLE_COUNT_4_BIT;
constexpr std::uint32_t textures_most = 64;
constexpr std::uint64_t block_size = 16u << 20;
constexpr VkFormat depth_format = VK_FORMAT_D32_SFLOAT; // every device has it
constexpr std::uint64_t arena_size = 4u << 20;

std::unexpected<std::string> failed(const char *what, VkResult result)
{
  return std::unexpected(std::string(what) + " failed: VkResult " + std::to_string(int(result)));
}

vulkan_get_proc_t open_loader()
{
#if defined(_WIN32)
  static const HMODULE library = LoadLibraryA("vulkan-1.dll");
  return library ? reinterpret_cast<vulkan_get_proc_t>(reinterpret_cast<void *>(GetProcAddress(library, "vkGetInstanceProcAddr"))) : nullptr;
#else
#if defined(__APPLE__)
  constexpr const char *names[] = {"libvulkan.1.dylib", "libvulkan.dylib", "libMoltenVK.dylib"};
#else
  constexpr const char *names[] = {"libvulkan.so.1", "libvulkan.so"};
#endif
  static void *const library = [&]
  {
    void *found = nullptr;
    for (const char *name : names)
      found = found ? found : dlopen(name, RTLD_NOW | RTLD_LOCAL);
    return found;
  }();
  return library ? reinterpret_cast<vulkan_get_proc_t>(dlsym(library, "vkGetInstanceProcAddr")) : nullptr;
#endif
}

// The instance, the device and their functions. Everything made on the device holds this, so it goes
// last.
struct core_t
{
  vulkan_get_proc_t get_proc = nullptr;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  std::uint32_t family = 0;
  bool owned = false;
  bool measures = false; // and the device was made with what that takes
  VkPhysicalDeviceMemoryProperties memory{};
  std::string name;

#define X(function) PFN_##function function = nullptr;
  TESSERA_INSTANCE_FUNCTIONS(X)
  TESSERA_DEVICE_FUNCTIONS(X)
#undef X

  core_t() = default;
  core_t(const core_t &) = delete;
  core_t &operator=(const core_t &) = delete;
  ~core_t()
  {
    if (!owned)
      return;
    if (device && vkDestroyDevice)
      vkDestroyDevice(device, nullptr);
    if (instance && vkDestroyInstance)
      vkDestroyInstance(instance, nullptr);
  }

  result_t<void> load_instance()
  {
#define X(function)                                                                                                                                                                                                        \
  function = reinterpret_cast<PFN_##function>(get_proc(instance, #function));                                                                                                                                              \
  if (!function)                                                                                                                                                                                                           \
    return std::unexpected("the Vulkan loader has no " #function);
    TESSERA_INSTANCE_FUNCTIONS(X)
#undef X
    return {};
  }

  result_t<void> load_device()
  {
#define X(function)                                                                                                                                                                                                        \
  function = reinterpret_cast<PFN_##function>(vkGetDeviceProcAddr(device, #function));                                                                                                                                     \
  if (!function)                                                                                                                                                                                                           \
    return std::unexpected("the Vulkan device has no " #function);
    TESSERA_DEVICE_FUNCTIONS(X)
#undef X
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    name = std::string("vulkan: ") + properties.deviceName;
    return {};
  }

  [[nodiscard]] std::optional<std::uint32_t> memory_type(std::uint32_t allowed, VkMemoryPropertyFlags wanted) const
  {
    for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i)
    {
      if ((allowed & (1u << i)) != 0 && (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
        return i;
    }
    return std::nullopt;
  }
};

result_t<void> make_instance(core_t &core, std::span<const char *const> extensions)
{
  core.get_proc = open_loader();
  if (!core.get_proc)
    return std::unexpected("no Vulkan loader on this system");
  const auto create = reinterpret_cast<PFN_vkCreateInstance>(core.get_proc(nullptr, "vkCreateInstance"));
  const auto list_extensions = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(core.get_proc(nullptr, "vkEnumerateInstanceExtensionProperties"));
  const auto list_layers = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(core.get_proc(nullptr, "vkEnumerateInstanceLayerProperties"));
  if (!create || !list_extensions || !list_layers)
    return std::unexpected("the Vulkan loader is incomplete");

  std::vector<const char *> enabled(extensions.begin(), extensions.end());
  VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  application.pApplicationName = "tessera";
  application.apiVersion = VK_API_VERSION_1_0;
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  info.pApplicationInfo = &application;

  // MoltenVK is only listed to an instance that asks for incomplete implementations too.
  std::uint32_t count = 0;
  list_extensions(nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> available(count);
  list_extensions(nullptr, &count, available.data());
  if (std::ranges::any_of(available, [](const auto &e) { return std::string_view(e.extensionName) == VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME; }))
  {
    enabled.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
  }

  const char *validation = "VK_LAYER_KHRONOS_validation";
  const char *asked = std::getenv("TESSERA_VULKAN_VALIDATE");
  if (asked && std::string_view(asked) == "1")
  {
    list_layers(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    list_layers(&count, layers.data());
    if (std::ranges::any_of(layers, [&](const auto &l) { return std::string_view(l.layerName) == validation; }))
    {
      info.enabledLayerCount = 1;
      info.ppEnabledLayerNames = &validation;
    }
    else
    {
      std::fprintf(stderr, "tessera: %s is not installed, so nothing is validated\n", validation);
    }
  }
  info.enabledExtensionCount = std::uint32_t(enabled.size());
  info.ppEnabledExtensionNames = enabled.data();
  if (const auto result = create(&info, nullptr, &core.instance); result != VK_SUCCESS)
    return failed("vkCreateInstance", result);
  core.owned = true;
  return core.load_instance();
}

// Whether a queue family can present, asked without a window: Vulkan has a question for each window
// system, and only Windows' needs nothing of the program. Elsewhere a graphics family is taken to
// present, which holds for every desktop driver.
bool presents([[maybe_unused]] const core_t &core, [[maybe_unused]] VkPhysicalDevice device, [[maybe_unused]] std::uint32_t family)
{
#if defined(_WIN32)
  using function_t = VkBool32(VKAPI_PTR *)(VkPhysicalDevice, std::uint32_t);
  const auto ask = reinterpret_cast<function_t>(core.get_proc(core.instance, "vkGetPhysicalDeviceWin32PresentationSupportKHR"));
  return !ask || ask(device, family) == VK_TRUE;
#else
  return true;
#endif
}

result_t<void> make_device(core_t &core, bool shows)
{
  std::uint32_t count = 0;
  core.vkEnumeratePhysicalDevices(core.instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  core.vkEnumeratePhysicalDevices(core.instance, &count, devices.data());
  const auto rank = [&](VkPhysicalDevice device)
  {
    VkPhysicalDeviceProperties properties;
    core.vkGetPhysicalDeviceProperties(device, &properties);
    return properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 0 : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 2;
  };
  std::ranges::stable_sort(devices, {}, rank);

  std::vector<const char *> extensions;
  for (const auto candidate : devices)
  {
    std::uint32_t found = 0;
    core.vkEnumerateDeviceExtensionProperties(candidate, nullptr, &found, nullptr);
    std::vector<VkExtensionProperties> available(found);
    core.vkEnumerateDeviceExtensionProperties(candidate, nullptr, &found, available.data());
    const auto has = [&](std::string_view name) { return std::ranges::any_of(available, [&](const auto &e) { return name == e.extensionName; }); };
    if (shows && !has(VK_KHR_SWAPCHAIN_EXTENSION_NAME))
      continue;
    core.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &found, nullptr);
    std::vector<VkQueueFamilyProperties> families(found);
    core.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &found, families.data());
    for (std::uint32_t i = 0; i < found && !core.physical; ++i)
    {
      if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 && (!shows || presents(core, candidate, i)))
      {
        core.physical = candidate;
        core.family = i;
      }
    }
    if (!core.physical)
      continue;
    if (shows)
      extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (has("VK_KHR_portability_subset"))
      extensions.push_back("VK_KHR_portability_subset");
    break;
  }
  if (!core.physical)
    return std::unexpected("no Vulkan device can draw this");

  const float priority = 1.0f;
  VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue.queueFamilyIndex = core.family;
  queue.queueCount = 1;
  queue.pQueuePriorities = &priority;
  VkPhysicalDeviceFeatures features{};
  if (core.measures)
  {
    VkPhysicalDeviceFeatures there{};
    core.vkGetPhysicalDeviceFeatures(core.physical, &there);
    if (!there.pipelineStatisticsQuery)
      return std::unexpected("this Vulkan device cannot count what it draws");
    features.pipelineStatisticsQuery = VK_TRUE;
  }
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  info.pEnabledFeatures = &features;
  info.queueCreateInfoCount = 1;
  info.pQueueCreateInfos = &queue;
  info.enabledExtensionCount = std::uint32_t(extensions.size());
  info.ppEnabledExtensionNames = extensions.data();
  if (const auto result = core.vkCreateDevice(core.physical, &info, nullptr, &core.device); result != VK_SUCCESS)
    return failed("vkCreateDevice", result);
  if (auto loaded = core.load_device(); !loaded)
    return loaded;
  core.vkGetDeviceQueue(core.device, core.family, 0, &core.queue);
  return {};
}

// An image with memory of its own and a view.
struct image_t
{
  std::shared_ptr<core_t> core;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  extent_t extent;

  image_t() = default;
  image_t(const image_t &) = delete;
  image_t &operator=(const image_t &) = delete;
  ~image_t()
  {
    if (!core)
      return;
    if (view)
      core->vkDestroyImageView(core->device, view, nullptr);
    if (image)
      core->vkDestroyImage(core->device, image, nullptr);
    if (memory)
      core->vkFreeMemory(core->device, memory, nullptr);
  }
};

result_t<std::shared_ptr<image_t>> make_image(const std::shared_ptr<core_t> &core, extent_t extent, VkFormat format, VkSampleCountFlagBits samples, VkImageUsageFlags usage)
{
  auto made = std::make_shared<image_t>();
  made->core = core;
  made->extent = extent;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {std::uint32_t(extent.width), std::uint32_t(extent.height), 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = samples;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = usage;
  if (const auto result = core->vkCreateImage(core->device, &info, nullptr, &made->image); result != VK_SUCCESS)
    return failed("vkCreateImage", result);
  VkMemoryRequirements needs;
  core->vkGetImageMemoryRequirements(core->device, made->image, &needs);
  const auto type = core->memory_type(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (!type)
    return std::unexpected("no device memory for an image");
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.allocationSize = needs.size;
  allocate.memoryTypeIndex = *type;
  if (const auto result = core->vkAllocateMemory(core->device, &allocate, nullptr, &made->memory); result != VK_SUCCESS)
    return failed("vkAllocateMemory", result);
  core->vkBindImageMemory(core->device, made->image, made->memory, 0);
  VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view.image = made->image;
  view.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view.format = format;
  view.subresourceRange = {VkImageAspectFlags(format == depth_format ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1};
  if (const auto result = core->vkCreateImageView(core->device, &view, nullptr, &made->view); result != VK_SUCCESS)
    return failed("vkCreateImageView", result);
  return made;
}

// What a target draws into: the multisampled image and its framebuffer. Only frames of this device
// use it; the resolved picture may be sampled by somebody else's.
struct canvas_t
{
  std::shared_ptr<image_t> samples;
  std::shared_ptr<image_t> picture;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;
  // Once it has shown a scene.
  std::shared_ptr<image_t> depth;
  VkFramebuffer scene_framebuffer = VK_NULL_HANDLE;
  // Once a scene has shown it: `picture`, for a shader.
  VkDescriptorPool sets = VK_NULL_HANDLE;
  VkDescriptorSet set = VK_NULL_HANDLE;
  bool drawn = false;

  canvas_t() = default;
  canvas_t(const canvas_t &) = delete;
  canvas_t &operator=(const canvas_t &) = delete;
  ~canvas_t()
  {
    for (const auto made : {framebuffer, scene_framebuffer})
    {
      if (made)
        samples->core->vkDestroyFramebuffer(samples->core->device, made, nullptr);
    }
    if (set)
      samples->core->vkFreeDescriptorSets(samples->core->device, sets, 1, &set);
  }
};

struct block_t
{
  VkDeviceMemory memory = VK_NULL_HANDLE;
  std::uint32_t type = 0;
  range_allocator_t ranges;
};

struct stored_t
{
  VkBuffer buffer = VK_NULL_HANDLE;
  std::uint64_t offset = 0; // in `buffer`: a transient shares its arena's
  std::uint64_t size = 0;
  block_t *block = nullptr; // null for a transient
  std::uint64_t at = 0;     // in the block
};

struct glyph_texture_t
{
  std::shared_ptr<image_t> image;
  VkDescriptorSet set = VK_NULL_HANDLE;
};

// Memory the CPU writes: what is on its way to the GPU, and what one frame reads directly.
struct arena_t
{
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  std::byte *mapped = nullptr;
  std::uint64_t size = 0;
  std::uint64_t used = 0;
};

struct slice_t
{
  VkBuffer buffer = VK_NULL_HANDLE;
  std::uint64_t offset = 0;
  std::byte *mapped = nullptr;
};

// One submission. Uploads are recorded as they are asked for, the pass by render(). What is
// destroyed meanwhile waits here until the fence says the GPU has passed it.
struct slot_t
{
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  bool submitted = false;
  std::vector<arena_t> arenas;
  std::vector<stored_t> dead_buffers;
  std::vector<glyph_texture_t> dead_textures;
  std::vector<std::shared_ptr<void>> held;
  std::vector<std::uint32_t> transients;
  bool measured = false; // its queries were written
};

class vulkan_impl_t final : public vulkan_device_t
{
public:
  explicit vulkan_impl_t(std::shared_ptr<core_t> core)
    : _core(std::move(core))
    , _vk(*_core)
  {
  }

  ~vulkan_impl_t() override
  {
    _vk.vkDeviceWaitIdle(_vk.device);
    for (auto &slot : _slots)
    {
      empty(slot);
      for (auto &arena : slot.arenas)
        release(arena);
      if (slot.fence)
        _vk.vkDestroyFence(_vk.device, slot.fence, nullptr);
      if (slot.pool)
        _vk.vkDestroyCommandPool(_vk.device, slot.pool, nullptr);
    }
    for (auto &[id, buffer] : _buffers)
      free_now(buffer);
    _canvases.clear();
    _textures.clear();
    for (auto &block : _blocks)
      _vk.vkFreeMemory(_vk.device, block->memory, nullptr);
    for (const auto &pipelines : {_pipelines, _over_pipelines, _scene_pipelines})
    {
      for (const auto pipeline : pipelines)
      {
        if (pipeline)
          _vk.vkDestroyPipeline(_vk.device, pipeline, nullptr);
      }
    }
    if (_layout)
      _vk.vkDestroyPipelineLayout(_vk.device, _layout, nullptr);
    if (_descriptors)
      _vk.vkDestroyDescriptorPool(_vk.device, _descriptors, nullptr);
    if (_set_layout)
      _vk.vkDestroyDescriptorSetLayout(_vk.device, _set_layout, nullptr);
    if (_sampler)
      _vk.vkDestroySampler(_vk.device, _sampler, nullptr);
    for (const auto pass : {_pass, _scene_pass})
    {
      if (pass)
        _vk.vkDestroyRenderPass(_vk.device, pass, nullptr);
    }
    for (const auto queries : {_times, _counts})
    {
      if (queries)
        _vk.vkDestroyQueryPool(_vk.device, queries, nullptr);
    }
  }

  result_t<void> open()
  {
    for (auto &slot : _slots)
    {
      VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
      pool.queueFamilyIndex = _vk.family;
      if (const auto result = _vk.vkCreateCommandPool(_vk.device, &pool, nullptr, &slot.pool); result != VK_SUCCESS)
        return failed("vkCreateCommandPool", result);
      VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      commands.commandPool = slot.pool;
      commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      commands.commandBufferCount = 1;
      if (const auto result = _vk.vkAllocateCommandBuffers(_vk.device, &commands, &slot.commands); result != VK_SUCCESS)
        return failed("vkAllocateCommandBuffers", result);
      VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      if (const auto result = _vk.vkCreateFence(_vk.device, &fence, nullptr, &slot.fence); result != VK_SUCCESS)
        return failed("vkCreateFence", result);
    }
    for (const bool scene : {false, true})
    {
      if (auto made = make_pass(scene); !made)
        return made;
    }
    if (auto made = _vk.measures ? make_queries() : result_t<void>(); !made)
      return made;
    return make_pipelines();
  }

  [[nodiscard]] std::string name() const override
  {
    return _vk.name;
  }

  [[nodiscard]] vulkan_handles_t handles() const override
  {
    return {.instance = _vk.instance, .physical_device = _vk.physical, .device = _vk.device, .queue = _vk.queue, .queue_family = _vk.family, .get_instance_proc_addr = _vk.get_proc};
  }

  result_t<buffer_t> create_buffer(buffer_kind_t kind, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    auto slot = begin();
    if (!slot)
      return std::unexpected(slot.error());
    stored_t stored;
    stored.size = data.size();
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = data.size();
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | (kind == buffer_kind_t::index ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    if (const auto result = _vk.vkCreateBuffer(_vk.device, &info, nullptr, &stored.buffer); result != VK_SUCCESS)
      return failed("vkCreateBuffer", result);
    VkMemoryRequirements needs;
    _vk.vkGetBufferMemoryRequirements(_vk.device, stored.buffer, &needs);
    auto staged = stage(data);
    auto placed = staged ? place(needs, stored) : result_t<void>(std::unexpected(staged.error()));
    if (!placed)
    {
      _vk.vkDestroyBuffer(_vk.device, stored.buffer, nullptr);
      return std::unexpected(placed.error());
    }
    _vk.vkBindBufferMemory(_vk.device, stored.buffer, stored.block->memory, stored.at);
    const VkBufferCopy copy{staged->offset, 0, data.size()};
    _vk.vkCmdCopyBuffer((*slot)->commands, staged->buffer, stored.buffer, 1, &copy);
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, stored);
    _buffer_bytes += stored.size;
    return buffer_t{id};
  }

  result_t<buffer_t> create_transient(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    auto slot = begin();
    if (!slot)
      return std::unexpected(slot.error());
    auto staged = stage(data);
    if (!staged)
      return std::unexpected(staged.error());
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, stored_t{.buffer = staged->buffer, .offset = staged->offset, .size = data.size()});
    (*slot)->transients.push_back(id);
    return buffer_t{id};
  }

  void destroy(buffer_t buffer) override
  {
    const auto it = _buffers.find(buffer.id);
    if (it == _buffers.end() || !it->second.block)
      return;
    _buffer_bytes -= it->second.size;
    _slots[_current].dead_buffers.push_back(it->second);
    _buffers.erase(it);
  }

  result_t<texture_t> create_texture(extent_t extent) override
  {
    auto slot = begin();
    if (!slot)
      return std::unexpected(slot.error());
    auto image = make_image(_core, extent, VK_FORMAT_R8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    if (!image)
      return std::unexpected(image.error());
    auto set = make_set(**image);
    if (!set)
      return std::unexpected(set.error());
    glyph_texture_t made{*image, *set};

    turn((*slot)->commands, (*image)->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    _vk.vkCmdClearColorImage((*slot)->commands, (*image)->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &whole);
    turn((*slot)->commands, (*image)->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const std::uint32_t id = ++_last_id;
    _textures.emplace(id, std::move(made));
    return texture_t{id};
  }

  result_t<void> update(texture_t texture, region_t region, std::span<const std::uint8_t> data) override
  {
    const auto it = _textures.find(texture.id);
    if (it == _textures.end())
      return std::unexpected("no such texture");
    const auto extent = it->second.image->extent;
    if (region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0 || region.x + region.width > extent.width || region.y + region.height > extent.height ||
        data.size() != std::size_t(region.width) * std::size_t(region.height))
      return std::unexpected("a texture update that does not fit");
    auto slot = begin();
    if (!slot)
      return std::unexpected(slot.error());
    auto staged = stage(std::as_bytes(data));
    if (!staged)
      return std::unexpected(staged.error());
    const auto commands = (*slot)->commands;
    turn(commands, it->second.image->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.bufferOffset = staged->offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {region.x, region.y, 0};
    copy.imageExtent = {std::uint32_t(region.width), std::uint32_t(region.height), 1};
    _vk.vkCmdCopyBufferToImage(commands, staged->buffer, it->second.image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    turn(commands, it->second.image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return {};
  }

  void destroy(texture_t texture) override
  {
    const auto it = _textures.find(texture.id);
    if (it == _textures.end())
      return;
    _slots[_current].dead_textures.push_back(std::move(it->second));
    _textures.erase(it);
  }

  result_t<target_t> create_target(extent_t extent) override
  {
    if (extent.width <= 0 || extent.height <= 0)
      return std::unexpected("a target with no size");
    auto canvas = std::make_shared<canvas_t>();
    auto samples = make_image(_core, extent, target_format, target_samples, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT);
    if (!samples)
      return std::unexpected(samples.error());
    auto picture = make_image(_core, extent, target_format, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (!picture)
      return std::unexpected(picture.error());
    canvas->samples = std::move(*samples);
    canvas->picture = std::move(*picture);
    const VkImageView views[] = {canvas->samples->view, canvas->picture->view};
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = _pass;
    info.attachmentCount = 2;
    info.pAttachments = views;
    info.width = std::uint32_t(extent.width);
    info.height = std::uint32_t(extent.height);
    info.layers = 1;
    if (const auto result = _vk.vkCreateFramebuffer(_vk.device, &info, nullptr, &canvas->framebuffer); result != VK_SUCCESS)
      return failed("vkCreateFramebuffer", result);
    const std::uint32_t id = ++_last_id;
    _canvases.emplace(id, std::move(canvas));
    return target_t{id};
  }

  void destroy(target_t target) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return;
    _slots[_current].held.push_back(std::move(it->second));
    _canvases.erase(it);
  }

  [[nodiscard]] vulkan_view_t view(target_t target) const override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return {};
    const auto &picture = it->second->picture;
    vulkan_view_t out;
    std::memcpy(&out.image_view, &picture->view, sizeof(picture->view));
    out.format = std::uint32_t(target_format);
    out.keep = picture;
    return out;
  }

  result_t<void> render(target_t target, const std::array<float, 4> &background, std::span<const scene_draw_t> scene, std::span<const draw_t> draws) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return std::unexpected("no such target");
    auto begun = begin();
    if (!begun)
      return std::unexpected(begun.error());
    auto &slot = **begun;
    auto &canvas = it->second;
    slot.held.push_back(canvas);

    VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    written.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
    _vk.vkCmdPipelineBarrier(slot.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &written, 0, nullptr, 0, nullptr);

    if (!scene.empty())
    {
      if (auto made = prepare(*canvas, scene); !made)
        return made;
    }
    for (const auto &part : scene)
    {
      if (part.type == scene_type_t::ground)
        slot.held.push_back(_canvases.find(part.picture.id)->second);
    }
    const auto extent = canvas->picture->extent;
    const auto linear = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
    VkClearValue clears[3]{};
    clears[2].depthStencil = {1, 0};
    clears[0].color = {{linear(background[0]) * background[3], linear(background[1]) * background[3], linear(background[2]) * background[3], background[3]}};
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = scene.empty() ? _pass : _scene_pass;
    pass.framebuffer = scene.empty() ? canvas->framebuffer : canvas->scene_framebuffer;
    pass.renderArea.extent = {std::uint32_t(extent.width), std::uint32_t(extent.height)};
    pass.clearValueCount = scene.empty() ? 1 : 3;
    pass.pClearValues = clears;
    const auto query = std::uint32_t(_current);
    if (_vk.measures)
    {
      _vk.vkCmdResetQueryPool(slot.commands, _times, query * 2, 2);
      _vk.vkCmdResetQueryPool(slot.commands, _counts, query, 1);
      _vk.vkCmdWriteTimestamp(slot.commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, _times, query * 2);
      _vk.vkCmdBeginQuery(slot.commands, _counts, query, 0);
    }
    _vk.vkCmdBeginRenderPass(slot.commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0, 0, float(extent.width), float(extent.height), 0, 1};
    _vk.vkCmdSetViewport(slot.commands, 0, 1, &viewport);
    _vk.vkCmdSetScissor(slot.commands, 0, 1, &pass.renderArea);

    std::string wrong = draw_scene(slot.commands, scene);
    const auto &pipelines = scene.empty() ? _pipelines : _over_pipelines;
    std::optional<draw_type_t> bound;
    buffer_t indices;
    for (const auto &draw : draws)
    {
      if (!wrong.empty())
        break;
      const auto vertices = _buffers.find(draw.vertices.id);
      if (draw.count == 0)
        continue;
      if (vertices == _buffers.end())
      {
        wrong = "a draw from a buffer that is not there";
        break;
      }
      if (bound != draw.type)
      {
        _vk.vkCmdBindPipeline(slot.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[std::size_t(draw.type)]);
        bound = draw.type;
      }
      auto constants = draw.constants;
      constants.target[0] = float(extent.width);
      constants.target[1] = float(extent.height);
      _vk.vkCmdPushConstants(slot.commands, _layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
      const std::uint64_t stride = draw.type == draw_type_t::line ? sizeof(line_segment_t) : draw.type == draw_type_t::glyph ? sizeof(glyph_t) : 0;
      const VkDeviceSize offset = vertices->second.offset + stride * draw.first;
      _vk.vkCmdBindVertexBuffers(slot.commands, 0, 1, &vertices->second.buffer, &offset);
      if (draw.type == draw_type_t::fill)
      {
        if (indices != draw.indices)
        {
          const auto found = _buffers.find(draw.indices.id);
          if (found == _buffers.end())
          {
            wrong = "a fill with no indices";
            break;
          }
          _vk.vkCmdBindIndexBuffer(slot.commands, found->second.buffer, found->second.offset, VK_INDEX_TYPE_UINT32);
          indices = draw.indices;
        }
        _vk.vkCmdDrawIndexed(slot.commands, draw.count, 1, draw.first, 0, 0);
        continue;
      }
      if (draw.type == draw_type_t::glyph)
      {
        const auto texture = _textures.find(draw.texture.id);
        if (texture == _textures.end())
        {
          wrong = "glyphs with no texture";
          break;
        }
        _vk.vkCmdBindDescriptorSets(slot.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, _layout, 0, 1, &texture->second.set, 0, nullptr);
      }
      _vk.vkCmdDraw(slot.commands, 6, draw.count, 0, 0);
    }
    _vk.vkCmdEndRenderPass(slot.commands);
    if (_vk.measures)
    {
      _vk.vkCmdEndQuery(slot.commands, _counts, query);
      _vk.vkCmdWriteTimestamp(slot.commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, _times, query * 2 + 1);
      slot.measured = true;
    }
    canvas->drawn = true;
    // They were for this frame. What they are in lives until the GPU is through with the slot.
    for (const auto id : slot.transients)
      _buffers.erase(id);
    slot.transients.clear();
    if (auto sent = submit(slot); !sent)
      return sent;
    if (!wrong.empty())
      return std::unexpected(wrong);
    return {};
  }

  result_t<std::vector<std::uint8_t>> read(target_t target) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end() || !it->second->drawn)
      return std::unexpected("a target nothing was drawn into");
    auto begun = begin();
    if (!begun)
      return std::unexpected(begun.error());
    auto &slot = **begun;
    const auto &picture = *it->second->picture;
    const std::size_t size = std::size_t(picture.extent.width) * std::size_t(picture.extent.height) * 4;
    auto room = reserve(size);
    if (!room)
      return std::unexpected(room.error());
    turn(slot.commands, picture.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.bufferOffset = room->offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {std::uint32_t(picture.extent.width), std::uint32_t(picture.extent.height), 1};
    _vk.vkCmdCopyImageToBuffer(slot.commands, picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, room->buffer, 1, &copy);
    turn(slot.commands, picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    written.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    _vk.vkCmdPipelineBarrier(slot.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &written, 0, nullptr, 0, nullptr);
    if (auto sent = submit(slot); !sent)
      return std::unexpected(sent.error());
    // The slot's fence is left signalled for its next begin(), and its arena is not written before.
    if (const auto result = _vk.vkWaitForFences(_vk.device, 1, &slot.fence, VK_TRUE, UINT64_MAX); result != VK_SUCCESS)
      return failed("vkWaitForFences", result);
    const auto *bytes = reinterpret_cast<const std::uint8_t *>(room->mapped);
    return std::vector<std::uint8_t>(bytes, bytes + size);
  }

  [[nodiscard]] vulkan_measure_t measured() const override
  {
    return _measured;
  }

  [[nodiscard]] stats_t stats() const override
  {
    return {.buffer_bytes = _buffer_bytes, .buffers = std::uint32_t(_buffers.size()), .memory_blocks = std::uint32_t(_blocks.size())};
  }

private:
  // ---- scenes

  // What a target needs to show a scene, and those it shows to be shown.
  result_t<void> prepare(canvas_t &canvas, std::span<const scene_draw_t> scene)
  {
    for (const auto &part : scene)
    {
      if (part.type != scene_type_t::ground)
        continue;
      const auto it = _canvases.find(part.picture.id);
      if (it == _canvases.end() || !it->second->drawn || it->second.get() == &canvas)
        return std::unexpected("ground with no picture");
      auto &shown = *it->second;
      if (shown.set)
        continue;
      auto set = make_set(*shown.picture);
      if (!set)
        return std::unexpected(set.error());
      shown.sets = _descriptors;
      shown.set = *set;
    }
    if (canvas.scene_framebuffer)
      return {};
    const auto extent = canvas.picture->extent;
    auto depth = make_image(_core, extent, depth_format, target_samples, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT);
    if (!depth)
      return std::unexpected(depth.error());
    canvas.depth = std::move(*depth);
    const VkImageView views[] = {canvas.samples->view, canvas.picture->view, canvas.depth->view};
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = _scene_pass;
    info.attachmentCount = 3;
    info.pAttachments = views;
    info.width = std::uint32_t(extent.width);
    info.height = std::uint32_t(extent.height);
    info.layers = 1;
    if (const auto result = _vk.vkCreateFramebuffer(_vk.device, &info, nullptr, &canvas.scene_framebuffer); result != VK_SUCCESS)
      return failed("vkCreateFramebuffer", result);
    return {};
  }

  // Says what was wrong, if anything was.
  std::string draw_scene(VkCommandBuffer commands, std::span<const scene_draw_t> scene)
  {
    std::optional<scene_type_t> bound;
    for (const auto &part : scene)
    {
      if (part.count == 0)
        continue;
      const auto vertices = _buffers.find(part.vertices.id);
      if (vertices == _buffers.end())
        return "part of a scene from a buffer that is not there";
      if (bound != part.type)
      {
        _vk.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, _scene_pipelines[std::size_t(part.type)]);
        bound = part.type;
      }
      _vk.vkCmdPushConstants(commands, _layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(part.constants), &part.constants);
      const bool point = part.type == scene_type_t::point;
      const VkDeviceSize offset = vertices->second.offset + (point ? sizeof(solid_vertex_t) * part.first : 0);
      _vk.vkCmdBindVertexBuffers(commands, 0, 1, &vertices->second.buffer, &offset);
      if (point)
      {
        _vk.vkCmdDraw(commands, 6, part.count, 0, 0);
        continue;
      }
      const auto indices = _buffers.find(part.indices.id);
      if (indices == _buffers.end())
        return "part of a scene with no indices";
      if (part.type == scene_type_t::ground)
        _vk.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, _layout, 0, 1, &_canvases.find(part.picture.id)->second->set, 0, nullptr);
      _vk.vkCmdBindIndexBuffer(commands, indices->second.buffer, indices->second.offset, VK_INDEX_TYPE_UINT32);
      _vk.vkCmdDrawIndexed(commands, part.count, 1, part.first, 0, 0);
    }
    return {};
  }

  // An image for a shader to read.
  result_t<VkDescriptorSet> make_set(const image_t &image)
  {
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = _descriptors;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &_set_layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (const auto result = _vk.vkAllocateDescriptorSets(_vk.device, &allocate, &set); result != VK_SUCCESS)
      return failed("vkAllocateDescriptorSets", result);
    const VkDescriptorImageInfo sampled{_sampler, image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &sampled;
    _vk.vkUpdateDescriptorSets(_vk.device, 1, &write, 0, nullptr);
    return set;
  }

  // ---- submissions

  // The slot being recorded, started if it is not. submit() left it empty and free to use.
  result_t<slot_t *> begin()
  {
    auto &slot = _slots[_current];
    if (_recording)
      return &slot;
    _vk.vkResetCommandPool(_vk.device, slot.pool, 0);
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (const auto result = _vk.vkBeginCommandBuffer(slot.commands, &info); result != VK_SUCCESS)
      return failed("vkBeginCommandBuffer", result);
    _recording = true;
    return &slot;
  }

  result_t<void> submit(slot_t &slot)
  {
    _recording = false;
    if (const auto result = _vk.vkEndCommandBuffer(slot.commands); result != VK_SUCCESS)
      return failed("vkEndCommandBuffer", result);
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &slot.commands;
    if (const auto result = _vk.vkQueueSubmit(_vk.queue, 1, &info, slot.fence); result != VK_SUCCESS)
      return failed("vkQueueSubmit", result);
    slot.submitted = true;
    _current = (_current + 1) % std::size(_slots);
    // The next slot is emptied now rather than when it is begun: destroy() puts things in it from
    // here on, and those have to wait for the submission just made.
    auto &next = _slots[_current];
    if (next.submitted)
    {
      if (const auto result = _vk.vkWaitForFences(_vk.device, 1, &next.fence, VK_TRUE, UINT64_MAX); result != VK_SUCCESS)
        return failed("vkWaitForFences", result);
      _vk.vkResetFences(_vk.device, 1, &next.fence);
      next.submitted = false;
      if (std::exchange(next.measured, false))
        read_queries(std::uint32_t(_current));
    }
    empty(next);
    return {};
  }

  void empty(slot_t &slot)
  {
    for (auto &buffer : slot.dead_buffers)
      free_now(buffer);
    slot.dead_buffers.clear();
    for (auto &texture : slot.dead_textures)
      _vk.vkFreeDescriptorSets(_vk.device, _descriptors, 1, &texture.set);
    slot.dead_textures.clear();
    slot.held.clear();
    for (const auto id : slot.transients)
      _buffers.erase(id);
    slot.transients.clear();
    // A burst of tiles leaves arenas a quiet map has no use for.
    while (slot.arenas.size() > 1)
    {
      release(slot.arenas.back());
      slot.arenas.pop_back();
    }
    for (auto &arena : slot.arenas)
      arena.used = 0;
  }

  void turn(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to)
  {
    struct side_t
    {
      VkPipelineStageFlags stage;
      VkAccessFlags access;
    };
    const auto side = [](VkImageLayout layout) -> side_t
    {
      switch (layout)
      {
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT};
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return {VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT};
      default:
        return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0};
      }
    };
    const auto before = side(from);
    const auto after = side(to);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = before.access;
    barrier.dstAccessMask = after.access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    _vk.vkCmdPipelineBarrier(commands, before.stage, after.stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  }

  // ---- memory

  result_t<slice_t> reserve(std::uint64_t size)
  {
    auto &slot = _slots[_current];
    for (auto &arena : slot.arenas)
    {
      const std::uint64_t offset = (arena.used + 15) & ~std::uint64_t(15);
      if (offset + size > arena.size)
        continue;
      arena.used = offset + size;
      return slice_t{arena.buffer, offset, arena.mapped + offset};
    }
    arena_t arena;
    arena.size = std::max(size, arena_size);
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = arena.size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (const auto result = _vk.vkCreateBuffer(_vk.device, &info, nullptr, &arena.buffer); result != VK_SUCCESS)
      return failed("vkCreateBuffer", result);
    VkMemoryRequirements needs;
    _vk.vkGetBufferMemoryRequirements(_vk.device, arena.buffer, &needs);
    const auto type = _vk.memory_type(needs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = type.value_or(0);
    void *mapped = nullptr;
    if (const auto result = _vk.vkAllocateMemory(_vk.device, &allocate, nullptr, &arena.memory); result != VK_SUCCESS)
    {
      release(arena);
      return failed("vkAllocateMemory", result);
    }
    _vk.vkBindBufferMemory(_vk.device, arena.buffer, arena.memory, 0);
    if (const auto result = _vk.vkMapMemory(_vk.device, arena.memory, 0, VK_WHOLE_SIZE, 0, &mapped); result != VK_SUCCESS)
    {
      release(arena);
      return failed("vkMapMemory", result);
    }
    arena.mapped = static_cast<std::byte *>(mapped);
    arena.used = size;
    slot.arenas.push_back(arena);
    return slice_t{arena.buffer, 0, arena.mapped};
  }

  result_t<slice_t> stage(std::span<const std::byte> data)
  {
    auto room = reserve(data.size());
    if (room)
      std::memcpy(room->mapped, data.data(), data.size());
    return room;
  }

  void release(arena_t &arena)
  {
    if (arena.buffer)
      _vk.vkDestroyBuffer(_vk.device, arena.buffer, nullptr);
    if (arena.memory)
      _vk.vkFreeMemory(_vk.device, arena.memory, nullptr);
  }

  // Where a buffer goes: a driver allows only some thousands of allocations, so buffers share
  // blocks.
  result_t<void> place(const VkMemoryRequirements &needs, stored_t &stored)
  {
    const auto type = _vk.memory_type(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (!type)
      return std::unexpected("no device memory for a buffer");
    for (auto &block : _blocks)
    {
      if (block->type != *type)
        continue;
      if (const auto at = block->ranges.allocate(needs.size, needs.alignment))
      {
        stored.block = block.get();
        stored.at = *at;
        return {};
      }
    }
    const std::uint64_t size = std::max<std::uint64_t>(needs.size, block_size);
    auto block = std::make_unique<block_t>(block_t{VK_NULL_HANDLE, *type, range_allocator_t(size)});
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = size;
    allocate.memoryTypeIndex = *type;
    if (const auto result = _vk.vkAllocateMemory(_vk.device, &allocate, nullptr, &block->memory); result != VK_SUCCESS)
      return failed("vkAllocateMemory", result);
    stored.block = block.get();
    stored.at = *block->ranges.allocate(needs.size, needs.alignment);
    _blocks.push_back(std::move(block));
    return {};
  }

  void free_now(stored_t &stored)
  {
    if (!stored.block)
      return;
    _vk.vkDestroyBuffer(_vk.device, stored.buffer, nullptr);
    stored.block->ranges.free(stored.at);
    // One empty block is kept, so that a tile that comes and goes does not take the driver along.
    if (stored.block->ranges.empty() && std::ranges::count_if(_blocks, [](const auto &b) { return b->ranges.empty(); }) > 1)
    {
      const auto it = std::ranges::find_if(_blocks, [&](const auto &b) { return b.get() == stored.block; });
      _vk.vkFreeMemory(_vk.device, (*it)->memory, nullptr);
      _blocks.erase(it);
    }
  }

  // ---- what is made once

  result_t<void> make_queries()
  {
    VkPhysicalDeviceProperties properties;
    _vk.vkGetPhysicalDeviceProperties(_vk.physical, &properties);
    _tick = double(properties.limits.timestampPeriod) * 1e-9;
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = std::uint32_t(std::size(_slots)) * 2;
    if (const auto result = _vk.vkCreateQueryPool(_vk.device, &info, nullptr, &_times); result != VK_SUCCESS)
      return failed("vkCreateQueryPool", result);
    info.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    info.queryCount = std::uint32_t(std::size(_slots));
    info.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
    if (const auto result = _vk.vkCreateQueryPool(_vk.device, &info, nullptr, &_counts); result != VK_SUCCESS)
      return failed("vkCreateQueryPool", result);
    return {};
  }

  void read_queries(std::uint32_t slot)
  {
    std::uint64_t times[2]{};
    std::uint64_t counts[3]{};
    _vk.vkGetQueryPoolResults(_vk.device, _times, slot * 2, 2, sizeof(times), times, sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    _vk.vkGetQueryPoolResults(_vk.device, _counts, slot, 1, sizeof(counts), counts, sizeof(counts), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    _measured = {.seconds = double(times[1] - times[0]) * _tick, .vertices = counts[0], .triangles = counts[1], .fragments = counts[2]};
  }

  // The one for a scene has a depth buffer as well.
  result_t<void> make_pass(bool scene)
  {
    VkAttachmentDescription attachments[3]{};
    attachments[0].format = target_format;
    attachments[0].samples = target_samples;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[1] = attachments[0];
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    attachments[2] = attachments[0];
    attachments[2].format = depth_format;
    attachments[2].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference depth{2, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference samples{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference picture{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &samples;
    subpass.pResolveAttachments = &picture;
    subpass.pDepthStencilAttachment = scene ? &depth : nullptr;
    // Whoever sampled the last picture is done before this one is written, and whoever samples this
    // one waits for it: both are submissions to the same queue.
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    if (scene)
    {
      // The depth buffer is cleared where the last frame's was still being used.
      const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      dependencies[0].srcStageMask |= tests;
      dependencies[0].dstStageMask |= tests;
      dependencies[0].srcAccessMask |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      dependencies[0].dstAccessMask |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = scene ? 3 : 2;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    if (const auto result = _vk.vkCreateRenderPass(_vk.device, &info, nullptr, scene ? &_scene_pass : &_pass); result != VK_SUCCESS)
      return failed("vkCreateRenderPass", result);
    return {};
  }

  result_t<void> make_pipelines()
  {
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (const auto result = _vk.vkCreateSampler(_vk.device, &sampler, nullptr, &_sampler); result != VK_SUCCESS)
      return failed("vkCreateSampler", result);
    VkDescriptorSetLayoutBinding binding{};
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = 1;
    set.pBindings = &binding;
    if (const auto result = _vk.vkCreateDescriptorSetLayout(_vk.device, &set, nullptr, &_set_layout); result != VK_SUCCESS)
      return failed("vkCreateDescriptorSetLayout", result);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, textures_most};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool.maxSets = textures_most;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    if (const auto result = _vk.vkCreateDescriptorPool(_vk.device, &pool, nullptr, &_descriptors); result != VK_SUCCESS)
      return failed("vkCreateDescriptorPool", result);
    const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants_t)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &_set_layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (const auto result = _vk.vkCreatePipelineLayout(_vk.device, &layout, nullptr, &_layout); result != VK_SUCCESS)
      return failed("vkCreatePipelineLayout", result);

    const VkVertexInputAttributeDescription fill[] = {{0, 0, VK_FORMAT_R16G16_SINT, 0}};
    const VkVertexInputAttributeDescription line[] = {
      {0, 0, VK_FORMAT_R16G16B16A16_SINT, 0},
      {1, 0, VK_FORMAT_R32_SFLOAT, offsetof(line_segment_t, along)},
    };
    const VkVertexInputAttributeDescription glyph[] = {
      {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
      {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(glyph_t, box)},
      {2, 0, VK_FORMAT_R16G16B16A16_UINT, offsetof(glyph_t, texels)},
      {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(glyph_t, color)},
      {4, 0, VK_FORMAT_R32_SFLOAT, offsetof(glyph_t, grow)},
    };
    const VkVertexInputAttributeDescription solid[] = {
      {0, 0, VK_FORMAT_R16G16_SINT, 0},
      {1, 0, VK_FORMAT_R32_SFLOAT, offsetof(solid_vertex_t, z)},
      {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(solid_vertex_t, look)},
    };
    // On the map alone, and over a scene: those are other passes, so other pipelines.
    for (const bool over : {false, true})
    {
      const auto pass = over ? _scene_pass : _pass;
      auto &into = over ? _over_pipelines : _pipelines;
      if (auto made = make_pipeline(into[0], pass, false, shaders::fill_vertex, shaders::fill_fragment, {0, sizeof(fill_vertex_t), VK_VERTEX_INPUT_RATE_VERTEX}, fill); !made)
        return made;
      if (auto made = make_pipeline(into[1], pass, false, shaders::line_vertex, shaders::line_fragment, {0, sizeof(line_segment_t), VK_VERTEX_INPUT_RATE_INSTANCE}, line); !made)
        return made;
      if (auto made = make_pipeline(into[2], pass, false, shaders::glyph_vertex, shaders::glyph_fragment, {0, sizeof(glyph_t), VK_VERTEX_INPUT_RATE_INSTANCE}, glyph); !made)
        return made;
    }
    const VkVertexInputBindingDescription corners{0, sizeof(solid_vertex_t), VK_VERTEX_INPUT_RATE_VERTEX};
    if (auto made = make_pipeline(_scene_pipelines[0], _scene_pass, true, shaders::ground_vertex, shaders::ground_fragment, corners, solid); !made)
      return made;
    if (auto made = make_pipeline(_scene_pipelines[1], _scene_pass, true, shaders::solid_vertex, shaders::solid_fragment, corners, solid); !made)
      return made;
    return make_pipeline(_scene_pipelines[2], _scene_pass, true, shaders::point_vertex, shaders::point_fragment, {0, sizeof(solid_vertex_t), VK_VERTEX_INPUT_RATE_INSTANCE}, solid);
  }

  result_t<void> make_pipeline(VkPipeline &into, VkRenderPass pass, bool depth, std::span<const std::uint32_t> vertex, std::span<const std::uint32_t> fragment, VkVertexInputBindingDescription binding,
                               std::span<const VkVertexInputAttributeDescription> attributes)
  {
    VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    const std::span<const std::uint32_t> code[] = {vertex, fragment};
    VkResult result = VK_SUCCESS;
    for (int i = 0; i < 2 && result == VK_SUCCESS; ++i)
    {
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = code[i].size_bytes();
      module.pCode = code[i].data();
      stages[i].stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
      stages[i].pName = "main";
      result = _vk.vkCreateShaderModule(_vk.device, &module, nullptr, &stages[i].module);
    }
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = std::uint32_t(attributes.size());
    input.pVertexAttributeDescriptions = attributes.data();
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = target_samples;
    VkPipelineDepthStencilStateCreateInfo hiding{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    hiding.depthTestEnable = hiding.depthWriteEnable = depth ? VK_TRUE : VK_FALSE;
    hiding.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    // Colour is premultiplied and linear; the sRGB format encodes it.
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blending.attachmentCount = 1;
    blending.pAttachments = &blend;
    const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &hiding;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamic;
    info.layout = _layout;
    info.renderPass = pass;
    if (result == VK_SUCCESS)
      result = _vk.vkCreateGraphicsPipelines(_vk.device, VK_NULL_HANDLE, 1, &info, nullptr, &into);
    for (const auto &stage : stages)
    {
      if (stage.module)
        _vk.vkDestroyShaderModule(_vk.device, stage.module, nullptr);
    }
    if (result != VK_SUCCESS)
      return failed("making a pipeline", result);
    return {};
  }

  std::shared_ptr<core_t> _core;
  core_t &_vk;

  // A frame of a map with heights is some submissions, and the CPU should not have to wait for its own.
  slot_t _slots[8];
  std::size_t _current = 0;
  bool _recording = false;

  std::uint32_t _last_id = 0;
  std::unordered_map<std::uint32_t, stored_t> _buffers;
  std::unordered_map<std::uint32_t, glyph_texture_t> _textures;
  std::unordered_map<std::uint32_t, std::shared_ptr<canvas_t>> _canvases;
  std::vector<std::unique_ptr<block_t>> _blocks;
  std::uint64_t _buffer_bytes = 0;

  VkRenderPass _pass = VK_NULL_HANDLE;
  VkRenderPass _scene_pass = VK_NULL_HANDLE;
  VkSampler _sampler = VK_NULL_HANDLE;
  VkDescriptorSetLayout _set_layout = VK_NULL_HANDLE;
  VkDescriptorPool _descriptors = VK_NULL_HANDLE;
  VkPipelineLayout _layout = VK_NULL_HANDLE;
  // By draw_type_t, and by scene_type_t.
  std::array<VkPipeline, 3> _pipelines{};
  std::array<VkPipeline, 3> _over_pipelines{};
  std::array<VkPipeline, 3> _scene_pipelines{};

  // Only with vulkan_config_t::measure: two timestamps and one set of counts for each slot.
  VkQueryPool _times = VK_NULL_HANDLE;
  VkQueryPool _counts = VK_NULL_HANDLE;
  double _tick = 0;
  vulkan_measure_t _measured;
};

result_t<std::unique_ptr<vulkan_device_t>> open_on(std::shared_ptr<core_t> core)
{
  auto device = std::make_unique<vulkan_impl_t>(std::move(core));
  if (auto opened = device->open(); !opened)
    return std::unexpected(opened.error());
  return device;
}
} // namespace

result_t<std::unique_ptr<vulkan_device_t>> create_vulkan_device(const vulkan_config_t &config)
{
  auto core = std::make_shared<core_t>();
  if (auto made = make_instance(*core, config.instance_extensions); !made)
    return std::unexpected(made.error());
  core->measures = config.measure;
  if (auto made = make_device(*core, !config.instance_extensions.empty()); !made)
    return std::unexpected(made.error());
  return open_on(std::move(core));
}

result_t<std::unique_ptr<vulkan_device_t>> create_vulkan_device(const vulkan_handles_t &shared)
{
  if (!shared.instance || !shared.physical_device || !shared.device || !shared.queue || !shared.get_instance_proc_addr)
    return std::unexpected("vulkan_handles_t is incomplete");
  auto core = std::make_shared<core_t>();
  core->get_proc = shared.get_instance_proc_addr;
  core->instance = static_cast<VkInstance>(shared.instance);
  core->physical = static_cast<VkPhysicalDevice>(shared.physical_device);
  core->device = static_cast<VkDevice>(shared.device);
  core->queue = static_cast<VkQueue>(shared.queue);
  core->family = shared.queue_family;
  if (auto loaded = core->load_instance(); !loaded)
    return std::unexpected(loaded.error());
  if (auto loaded = core->load_device(); !loaded)
    return std::unexpected(loaded.error());
  return open_on(std::move(core));
}
} // namespace tessera::gpu
