#include "tessera/gpu/webgpu.h"

namespace tessera::gpu
{
void request_webgpu_device(std::function<void(result_t<std::unique_ptr<webgpu_device_t>>)> done)
{
  done(std::unexpected("not written yet"));
}

result_t<std::unique_ptr<webgpu_device_t>> create_webgpu_device(const webgpu_handles_t &)
{
  return std::unexpected("not written yet");
}
} // namespace tessera::gpu
