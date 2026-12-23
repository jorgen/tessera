#include "tessera/gpu/d3d12.h"

namespace tessera::gpu
{
result_t<std::unique_ptr<d3d12_device_t>> create_d3d12_device()
{
  return std::unexpected("not written yet");
}

result_t<std::unique_ptr<d3d12_device_t>> create_d3d12_device(const d3d12_handles_t &)
{
  return std::unexpected("not written yet");
}
} // namespace tessera::gpu
