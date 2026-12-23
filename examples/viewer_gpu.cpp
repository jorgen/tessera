#include "viewer_gpu.h"

#include <coroutine>
#include <optional>
#include <string>
#include <utility>

#include <tessera/gpu/api.h>
#if defined(__EMSCRIPTEN__)
#include <tessera/gpu/webgpu.h>
#else
#include <tessera/gpu/gl.h>
#include <tessera/gpu/vulkan.h>
#endif
#if defined(_WIN32)
#include <tessera/gpu/d3d11.h>
#include <tessera/gpu/d3d12.h>
#elif defined(__APPLE__)
#include <tessera/gpu/metal.h>
#endif

namespace
{
namespace gpu = tessera::gpu;

template <typename T>
vui::native_texture_t kept(vui::native_texture_t texture, T &view)
{
  texture.keep = std::move(view.keep);
  return texture;
}

#if defined(__EMSCRIPTEN__)
// A device is asked for, and the browser answers in its own time.
struct webgpu_answer_t
{
  vio::event_loop_t &loop;
  std::optional<gpu::result_t<std::unique_ptr<gpu::webgpu_device_t>>> made;

  [[nodiscard]] bool await_ready() const noexcept
  {
    return false;
  }
  void await_suspend(std::coroutine_handle<> handle)
  {
    gpu::request_webgpu_device(
      [this, handle](auto device)
      {
        made = std::move(device);
        loop.run_in_loop([handle] { handle.resume(); });
      });
  }
  gpu::result_t<std::unique_ptr<gpu::webgpu_device_t>> await_resume()
  {
    return std::move(*made);
  }
};

vio::task_t<gpu::result_t<viewer_gpu_t>> with_webgpu(vio::event_loop_t &loop)
{
  auto made = co_await webgpu_answer_t{loop, {}};
  if (!made)
    co_return std::unexpected(made.error());
  auto *device = made->get();
  viewer_gpu_t out;
  out.picture = [device](gpu::target_t target)
  {
    auto view = device->view(target);
    return kept(vui::webgpu_texture(view.texture_view, view.format), view);
  };
  out.lend = [device](vui::run_config_t &config)
  {
    const auto lent = device->handles();
    config.api = vui::render_api_t::webgpu;
    config.webgpu_device = vui::webgpu_device_t{.instance = lent.instance, .adapter = lent.adapter, .device = lent.device};
  };
  out.device = std::move(*made);
  co_return out;
}
#else
gpu::result_t<viewer_gpu_t> with_vulkan(vui::display_t &display)
{
  const auto extensions = vui::vulkan_required_instance_extensions(display);
  auto made = gpu::create_vulkan_device({.instance_extensions = extensions});
  if (!made)
    return std::unexpected(made.error());
  auto *device = made->get();
  viewer_gpu_t out;
  out.picture = [device](gpu::target_t target)
  {
    auto view = device->view(target);
    return kept(vui::vulkan_texture(view.image_view, view.format), view);
  };
  out.lend = [device](vui::run_config_t &config)
  {
    const auto lent = device->handles();
    config.api = vui::render_api_t::vulkan;
    config.vulkan_device = vui::vulkan_device_t{
      .instance = lent.instance, .physical_device = lent.physical_device, .device = lent.device, .queue = lent.queue, .queue_family = lent.queue_family, .get_instance_proc_addr = lent.get_instance_proc_addr};
  };
  out.device = std::move(*made);
  return out;
}

gpu::result_t<viewer_gpu_t> with_gl(vui::window_t &window)
{
  auto context = vui::gl_context_t::create(window, {.major = 4, .minor = 1, .depth_bits = 0, .stencil_bits = 0});
  if (!context)
    return std::unexpected(context.error().msg);
  viewer_gpu_t out;
  out.context = std::make_unique<vui::gl_context_t>(std::move(*context));
  auto *shared = out.context.get();
  if (auto current = shared->make_current(); !current)
    return std::unexpected(current.error().msg);
  auto made = gpu::create_gl_device([shared](const char *name) { return shared->proc_address(name); });
  if (!made)
    return std::unexpected(made.error());
  auto *device = made->get();
  out.picture = [device](gpu::target_t target)
  {
    auto view = device->view(target);
    return kept(vui::gl_texture(view.name, view.internal_format), view);
  };
  out.lend = [shared](vui::run_config_t &config)
  {
    config.api = vui::render_api_t::gl;
    config.gl_context = shared;
  };
  out.device = std::move(*made);
  return out;
}
#endif

#if defined(_WIN32)
gpu::result_t<viewer_gpu_t> with_d3d11()
{
  auto made = gpu::create_d3d11_device();
  if (!made)
    return std::unexpected(made.error());
  auto *device = made->get();
  viewer_gpu_t out;
  out.picture = [device](gpu::target_t target)
  {
    auto view = device->view(target);
    return kept(vui::d3d11_texture(view.shader_resource_view), view);
  };
  out.lend = [device](vui::run_config_t &config)
  {
    config.api = vui::render_api_t::d3d11;
    config.d3d11_device = vui::d3d11_device_t{device->handle()};
  };
  out.device = std::move(*made);
  return out;
}

gpu::result_t<viewer_gpu_t> with_d3d12()
{
  auto made = gpu::create_d3d12_device();
  if (!made)
    return std::unexpected(made.error());
  auto *device = made->get();
  viewer_gpu_t out;
  out.picture = [device](gpu::target_t target)
  {
    auto view = device->view(target);
    return kept(vui::d3d12_texture(view.resource), view);
  };
  out.lend = [device](vui::run_config_t &config)
  {
    config.api = vui::render_api_t::d3d12;
    config.d3d12_device = vui::d3d12_device_t{.device = device->handles().device, .queue = device->handles().queue};
  };
  out.device = std::move(*made);
  return out;
}
#elif defined(__APPLE__)
gpu::result_t<viewer_gpu_t> with_metal()
{
  auto made = gpu::create_metal_device();
  if (!made)
    return std::unexpected(made.error());
  auto *device = made->get();
  viewer_gpu_t out;
  out.picture = [device](gpu::target_t target)
  {
    auto view = device->view(target);
    return kept(vui::metal_texture(view.texture), view);
  };
  out.lend = [device](vui::run_config_t &config)
  {
    config.api = vui::render_api_t::metal;
    config.metal_device = vui::metal_device_t{device->handle()};
  };
  out.device = std::move(*made);
  return out;
}
#endif
} // namespace

vio::task_t<gpu::result_t<viewer_gpu_t>> make_viewer_gpu([[maybe_unused]] vio::event_loop_t &loop, [[maybe_unused]] vui::display_t &display, [[maybe_unused]] vui::window_t &window, gpu::api_t api)
{
  std::string why;
  for (const auto each : gpu::built_apis())
  {
    if (api != gpu::api_t::automatic && api != each)
      continue;
    gpu::result_t<viewer_gpu_t> made = std::unexpected("this viewer has no way to show it");
    switch (each)
    {
#if defined(__EMSCRIPTEN__)
    case gpu::api_t::webgpu:
      made = co_await with_webgpu(loop);
      break;
#else
    case gpu::api_t::vulkan:
      made = with_vulkan(display);
      break;
    case gpu::api_t::gl:
      made = with_gl(window);
      break;
#endif
#if defined(_WIN32)
    case gpu::api_t::d3d11:
      made = with_d3d11();
      break;
    case gpu::api_t::d3d12:
      made = with_d3d12();
      break;
#elif defined(__APPLE__)
    case gpu::api_t::metal:
      made = with_metal();
      break;
#endif
    default:
      break;
    }
    if (made)
    {
      made->api = each;
      co_return made;
    }
    why += (why.empty() ? "" : "; ") + std::string(gpu::name_of(each)) + ": " + made.error();
  }
  co_return std::unexpected(why.empty() ? "this build has no " + std::string(gpu::name_of(api)) : why);
}
