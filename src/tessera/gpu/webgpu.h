#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "tessera/gpu/gpu.h"

// The WebGPU backend of tessera/gpu/gpu.h, in a browser only. Objects are passed as pointers, so
// this needs no webgpu.h. device_t::read() waits, which a browser forbids, so here it fails.
namespace tessera::gpu
{
struct webgpu_handles_t
{
  void *instance = nullptr; // WGPUInstance
  void *adapter = nullptr;  // WGPUAdapter
  void *device = nullptr;   // WGPUDevice
};

// The picture of a target.
struct webgpu_view_t
{
  void *texture_view = nullptr; // WGPUTextureView
  std::uint32_t format = 0;     // WGPUTextureFormat, an sRGB one
  // Holds it: keep it for as long as it is shown, whatever becomes of the target.
  std::shared_ptr<const void> keep;
};

class webgpu_device_t : public device_t
{
public:
  [[nodiscard]] virtual webgpu_handles_t handles() const = 0;
  [[nodiscard]] virtual webgpu_view_t view(target_t target) const = 0;
};

// Ask the browser for a device. `done` is called once, later, from the browser's own loop.
void request_webgpu_device(std::function<void(result_t<std::unique_ptr<webgpu_device_t>>)> done);
// On a device the program has.
[[nodiscard]] result_t<std::unique_ptr<webgpu_device_t>> create_webgpu_device(const webgpu_handles_t &shared);
} // namespace tessera::gpu
