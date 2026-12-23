#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "tessera/gpu/gpu.h"

// The Vulkan backend of tessera/gpu/gpu.h. Handles are passed as pointers, so this needs no
// vulkan.h; the loader is opened at run time and nothing is linked.
namespace tessera::gpu
{
using vulkan_proc_t = void (*)();
using vulkan_get_proc_t = vulkan_proc_t (*)(void *instance, const char *name);

// A Vulkan device and the one queue everything goes to.
struct vulkan_handles_t
{
  void *instance = nullptr;
  void *physical_device = nullptr;
  void *device = nullptr;
  void *queue = nullptr;
  std::uint32_t queue_family = 0;
  vulkan_get_proc_t get_instance_proc_addr = nullptr;
};

struct vulkan_config_t
{
  // What a window needs of the instance. With any, the device gets VK_KHR_swapchain too, and is
  // one whose queue can present. Empty: nothing is shown, only read back.
  std::span<const char *const> instance_extensions;
  // Time and count what every render() does on the GPU, for vulkan_device_t::measured().
  bool measure = false;
};

// What the GPU did for one render(): how long, and how many times each shader ran.
struct vulkan_measure_t
{
  double seconds = 0;
  std::uint64_t vertices = 0;
  std::uint64_t triangles = 0; // left after clipping
  std::uint64_t fragments = 0;
};

// The picture of a target as something else on the same device can sample it. It is in
// VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL after every render().
struct vulkan_view_t
{
  std::uint64_t image_view = 0; // VkImageView
  std::uint32_t format = 0;     // VkFormat
  // Holds the picture, and the device under it: keep it until the last frame that samples the view
  // is done, whatever becomes of the target.
  std::shared_ptr<const void> keep;
};

class vulkan_device_t : public device_t
{
public:
  // For another renderer to share: a window's, say. All of it lives as long as this device and
  // every vulkan_view_t::keep taken from it, and is used from this device's thread.
  [[nodiscard]] virtual vulkan_handles_t handles() const = 0;
  [[nodiscard]] virtual vulkan_view_t view(target_t target) const = 0;
  // The last render() the GPU has finished, which is some behind. Zero without vulkan_config_t::measure.
  [[nodiscard]] virtual vulkan_measure_t measured() const = 0;
};

// An instance and a device of its own. TESSERA_VULKAN_VALIDATE=1 turns on the validation layer,
// where it is installed, and prints what it says.
[[nodiscard]] result_t<std::unique_ptr<vulkan_device_t>> create_vulkan_device(const vulkan_config_t &config = {});
// On a device the program has.
[[nodiscard]] result_t<std::unique_ptr<vulkan_device_t>> create_vulkan_device(const vulkan_handles_t &shared);
} // namespace tessera::gpu
