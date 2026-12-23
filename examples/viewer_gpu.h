#pragma once

#include <functional>
#include <memory>

#include <vui/context.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

#include <tessera/gpu/gpu.h>

// The device the map is drawn with and vui with it, whichever API that is.
struct viewer_gpu_t
{
  tessera::gpu::api_t api = tessera::gpu::api_t::automatic;
  // GL's, which the device draws in, so it goes last.
  std::unique_ptr<vui::gl_context_t> context;
  std::unique_ptr<tessera::gpu::device_t> device;
  // A target's picture as vui shows it.
  std::function<vui::native_texture_t(tessera::gpu::target_t)> picture;
  // Lends the device to vui.
  std::function<void(vui::run_config_t &)> lend;
};

// `automatic` is the first of built_apis() that has a device.
[[nodiscard]] vio::task_t<tessera::gpu::result_t<viewer_gpu_t>> make_viewer_gpu(vio::event_loop_t &loop, vui::display_t &display, vui::window_t &window, tessera::gpu::api_t api);
