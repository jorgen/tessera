#include "tessera/gpu/metal.h"

namespace tessera::gpu
{
result_t<std::unique_ptr<metal_device_t>> create_metal_device(void *)
{
  return std::unexpected("not written yet");
}
} // namespace tessera::gpu
