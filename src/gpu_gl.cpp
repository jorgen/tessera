#include "tessera/gpu/gl.h"

namespace tessera::gpu
{
result_t<std::unique_ptr<gl_device_t>> create_gl_device(gl_get_proc_t)
{
  return std::unexpected("not written yet");
}

result_t<std::unique_ptr<gl_device_t>> create_gl_device()
{
  return std::unexpected("not written yet");
}
} // namespace tessera::gpu
