#include "tessera/gpu/api.h"

#include <array>
#include <cstdlib>
#include <utility>

#if defined(__EMSCRIPTEN__)
#include "tessera/gpu/webgpu.h"
#else
#include "tessera/gpu/gl.h"
#include "tessera/gpu/vulkan.h"
#endif
#if defined(_WIN32)
#include "tessera/gpu/d3d11.h"
#include "tessera/gpu/d3d12.h"
#elif defined(__APPLE__)
#include "tessera/gpu/metal.h"
#endif

namespace tessera::gpu
{
namespace
{
constexpr std::array<std::pair<api_t, std::string_view>, 7> names{{
  {api_t::automatic, "automatic"},
  {api_t::vulkan, "vulkan"},
  {api_t::gl, "gl"},
  {api_t::d3d11, "d3d11"},
  {api_t::d3d12, "d3d12"},
  {api_t::metal, "metal"},
  {api_t::webgpu, "webgpu"},
}};

template <typename T>
result_t<std::unique_ptr<device_t>> plain(result_t<std::unique_ptr<T>> made)
{
  if (!made)
    return std::unexpected(std::move(made.error()));
  return std::unique_ptr<device_t>(std::move(*made));
}
} // namespace

std::vector<api_t> built_apis()
{
#if defined(__EMSCRIPTEN__)
  return {api_t::webgpu};
#elif defined(_WIN32)
  return {api_t::vulkan, api_t::d3d12, api_t::d3d11, api_t::gl};
#elif defined(__APPLE__)
  return {api_t::metal, api_t::vulkan, api_t::gl};
#else
  return {api_t::vulkan, api_t::gl};
#endif
}

std::string_view name_of(api_t api) noexcept
{
  for (const auto &[value, name] : names)
  {
    if (value == api)
      return name;
  }
  return "unknown";
}

std::optional<api_t> api_named(std::string_view name) noexcept
{
  for (const auto &[value, known] : names)
  {
    if (known == name)
      return value;
  }
  return std::nullopt;
}

api_t api_from_environment() noexcept
{
  const char *asked = std::getenv("TESSERA_API");
  return asked ? api_named(asked).value_or(api_t::automatic) : api_t::automatic;
}

result_t<std::unique_ptr<device_t>> create_device(api_t api)
{
  switch (api)
  {
  case api_t::automatic: {
    std::string why;
    for (const auto each : built_apis())
    {
      auto made = create_device(each);
      if (made)
        return made;
      why += (why.empty() ? "" : "; ") + std::string(name_of(each)) + ": " + made.error();
    }
    return std::unexpected("no device (" + why + ")");
  }
#if !defined(__EMSCRIPTEN__)
  case api_t::vulkan:
    return plain(create_vulkan_device());
  case api_t::gl:
    return plain(create_gl_device());
#endif
#if defined(_WIN32)
  case api_t::d3d11:
    return plain(create_d3d11_device());
  case api_t::d3d12:
    return plain(create_d3d12_device());
#elif defined(__APPLE__)
  case api_t::metal:
    return plain(create_metal_device());
#endif
#if defined(__EMSCRIPTEN__)
  case api_t::webgpu:
    return std::unexpected("a WebGPU device is asked for with request_webgpu_device");
#endif
  default:
    return std::unexpected("this build has no " + std::string(name_of(api)));
  }
}
} // namespace tessera::gpu
