#pragma once

#include <memory>

#include "tessera/gpu/gpu.h"

// The Metal backend of tessera/gpu/gpu.h, on Apple's systems only. Objects are passed as bridged
// pointers, so this is plain C++.
namespace tessera::gpu
{
// The picture of a target. What draws into it is committed by the time render() returns.
struct metal_view_t
{
  void *texture = nullptr; // id<MTLTexture>, of an sRGB format
  // Holds it: keep it for as long as it is shown, whatever becomes of the target.
  std::shared_ptr<const void> keep;
};

class metal_device_t : public device_t
{
public:
  [[nodiscard]] virtual void *handle() const = 0; // id<MTLDevice>
  [[nodiscard]] virtual metal_view_t view(target_t target) const = 0;
};

// On the system's own device, or an id<MTLDevice> the program has.
[[nodiscard]] result_t<std::unique_ptr<metal_device_t>> create_metal_device(void *shared = nullptr);
} // namespace tessera::gpu
