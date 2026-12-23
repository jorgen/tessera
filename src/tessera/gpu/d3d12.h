#pragma once

#include <memory>

#include "tessera/gpu/gpu.h"

// The Direct3D 12 backend of tessera/gpu/gpu.h, on Windows only. d3d12.dll is opened at run time and
// nothing is linked. Objects are passed as pointers, so this needs no d3d12.h.
namespace tessera::gpu
{
struct d3d12_handles_t
{
  void *device = nullptr; // ID3D12Device *
  void *queue = nullptr;  // ID3D12CommandQueue *, a direct one: everything goes to it
};

// The picture of a target. It is in D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE after every render().
struct d3d12_view_t
{
  void *resource = nullptr; // ID3D12Resource *, of an sRGB format
  // Holds it: keep it until the last frame that samples it is done, whatever becomes of the target.
  std::shared_ptr<const void> keep;
};

class d3d12_device_t : public device_t
{
public:
  [[nodiscard]] virtual d3d12_handles_t handles() const = 0;
  [[nodiscard]] virtual d3d12_view_t view(target_t target) const = 0;
};

// A device of its own: the GPU's, or else WARP. TESSERA_D3D12_WARP=1 asks for WARP, and
// TESSERA_D3D_DEBUG=1 for the debug layer, where it is installed.
[[nodiscard]] result_t<std::unique_ptr<d3d12_device_t>> create_d3d12_device();
// On a device and a queue the program has.
[[nodiscard]] result_t<std::unique_ptr<d3d12_device_t>> create_d3d12_device(const d3d12_handles_t &shared);
} // namespace tessera::gpu
