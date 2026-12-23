#pragma once

#include <memory>

#include "tessera/gpu/gpu.h"

// The Direct3D 11 backend of tessera/gpu/gpu.h, on Windows only. d3d11.dll is opened at run time and
// nothing is linked. Objects are passed as pointers, so this needs no d3d11.h.
namespace tessera::gpu
{
// The picture of a target as something else on the device samples it.
struct d3d11_view_t
{
  void *shader_resource_view = nullptr; // ID3D11ShaderResourceView *, of an sRGB format
  // Holds it: keep it for as long as it is shown, whatever becomes of the target.
  std::shared_ptr<const void> keep;
};

class d3d11_device_t : public device_t
{
public:
  [[nodiscard]] virtual void *handle() const = 0; // ID3D11Device *
  [[nodiscard]] virtual d3d11_view_t view(target_t target) const = 0;
};

// A device of its own: the GPU's, or else WARP. TESSERA_D3D11_WARP=1 asks for WARP, and
// TESSERA_D3D_DEBUG=1 for the debug layer, where it is installed.
[[nodiscard]] result_t<std::unique_ptr<d3d11_device_t>> create_d3d11_device();
// On an ID3D11Device the program has, of feature level 11_0. It draws with the immediate context and
// leaves that in the state it last set, with no target bound.
[[nodiscard]] result_t<std::unique_ptr<d3d11_device_t>> create_d3d11_device(void *shared);
} // namespace tessera::gpu
