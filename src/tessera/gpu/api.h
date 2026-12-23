#pragma once

#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "tessera/gpu/gpu.h"

// A backend by its name, for a program that shares its device with nothing.
namespace tessera::gpu
{
// Those this build has, the one `automatic` tries first first. One may still find no device.
[[nodiscard]] std::vector<api_t> built_apis();
[[nodiscard]] std::string_view name_of(api_t api) noexcept;
// "vulkan", "gl", "d3d11", "d3d12", "metal", "webgpu" or "automatic".
[[nodiscard]] std::optional<api_t> api_named(std::string_view name) noexcept;
// What TESSERA_API in the environment says, or automatic.
[[nodiscard]] api_t api_from_environment() noexcept;

// A device with no window. `automatic` takes the first of built_apis() that has one. WebGPU's
// cannot be made without waiting, which a browser forbids: see webgpu.h.
[[nodiscard]] result_t<std::unique_ptr<device_t>> create_device(api_t api = api_t::automatic);
} // namespace tessera::gpu
