#pragma once

#include <doctest/doctest.h>

#include <memory>

#include "tessera/gpu/vulkan.h"

// The machine's own Vulkan device, or null where there is none, which the test then says.
inline std::unique_ptr<tessera::gpu::vulkan_device_t> test_device()
{
  auto device = tessera::gpu::create_vulkan_device();
  if (!device)
  {
    MESSAGE("skipped, with no device: " << device.error());
    return nullptr;
  }
  return std::move(*device);
}
