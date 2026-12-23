#include "tessera/gpu/d3d11.h"

namespace tessera::gpu
{
result_t<std::unique_ptr<d3d11_device_t>> create_d3d11_device()
{
  return std::unexpected("not written yet");
}

result_t<std::unique_ptr<d3d11_device_t>> create_d3d11_device(void *)
{
  return std::unexpected("not written yet");
}
} // namespace tessera::gpu
