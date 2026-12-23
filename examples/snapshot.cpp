// A map as a picture, with no window: what the library needs is a loop, a device and a source.
//
//   tessera_snapshot out.ppm <lat> <lon> <zoom> [width height [scale [bearing in degrees [style]]]]
//
// A style is one of tessera::styles(), such as fjord-light, which is what it is without one.
//
// TESSERA_TILES is another place to get tiles from: a URL with {z}, {x} and {y} in it. TESSERA_API is
// what to draw with: vulkan, gl, d3d11, d3d12 or metal.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <numbers>
#include <print>
#include <string_view>

#include <vio/operation/sleep.h>
#include <vio/run.h>

#include <tessera/gpu/api.h>
#include <tessera/map.h>

using namespace std::chrono_literals;

namespace
{
struct options_t
{
  const char *path = nullptr;
  tessera::view_t view;
  tessera::style_t (*style)() = tessera::fjord_light;
};

vio::task_t<int> draw(vio::event_loop_t &loop, tessera::gpu::device_t &device, const options_t &options)
{
  tessera::http_source_config_t from;
  if (const char *url = std::getenv("TESSERA_TILES"))
    from.url = url;
  const auto source = tessera::make_http_source(loop, from);
  tessera::map_config_t config;
  config.style = options.style();
  auto map = tessera::map_t::create(loop, device, *source, std::move(config));
  auto target = device.create_target(options.view.size);
  if (!map || !target)
  {
    std::println(stderr, "{}", map ? target.error() : map.error());
    co_return 1;
  }
  int status = 0;
  const auto start = std::chrono::steady_clock::now();
  for (;;)
  {
    const auto frame = (*map)->render(*target, options.view);
    if (!frame)
    {
      std::println(stderr, "{}", frame.error());
      status = 1;
      break;
    }
    const auto spent = std::chrono::steady_clock::now() - start;
    if (frame->missing == 0 || spent > 60s)
    {
      std::println("{} tiles, {} draws, {} labels, {:.1f} MB on the GPU, {} missing, {:.2f} s", frame->tiles, frame->draws, frame->labels, double(frame->gpu_bytes) / 1e6, frame->missing,
                   std::chrono::duration<double>(spent).count());
      status = frame->missing == 0 ? 0 : 1;
      break;
    }
    (void)co_await vio::sleep(loop, 10ms);
  }
  co_await (*map)->close();
  const auto pixels = device.read(*target);
  if (!pixels)
  {
    std::println(stderr, "{}", pixels.error());
    co_return 1;
  }
  std::ofstream file(options.path, std::ios::binary);
  file << "P6\n" << options.view.size.width << ' ' << options.view.size.height << "\n255\n";
  for (std::size_t i = 0; i < pixels->size(); i += 4)
    file.write(reinterpret_cast<const char *>(pixels->data() + i), 3);
  co_return file ? status : 1;
}
} // namespace

int main(int argc, char **argv)
{
  if (argc < 5)
  {
    std::println(stderr, "tessera_snapshot out.ppm <lat> <lon> <zoom> [width height [scale [bearing [style]]]]");
    return 2;
  }
  const auto number = [&](int i, double otherwise) { return argc > i ? std::atof(argv[i]) : otherwise; };
  options_t options;
  options.path = argv[1];
  options.view.center = tessera::to_world({number(2, 0), number(3, 0)});
  options.view.zoom = number(4, 0);
  options.view.size = {int(number(5, 1024)), int(number(6, 768))};
  options.view.scale = number(7, 1);
  options.view.bearing = number(8, 0) * std::numbers::pi / 180;
  options.view.normalize();
  if (argc > 9)
  {
    const auto styles = tessera::styles();
    const auto found = std::ranges::find(styles, std::string_view(argv[9]), &tessera::named_style_t::name);
    if (found == styles.end())
    {
      std::print(stderr, "there is no style {}; there are", argv[9]);
      for (const auto &style : styles)
        std::print(stderr, " {}", style.name);
      std::println(stderr, "");
      return 2;
    }
    options.style = found->make;
  }

  auto device = tessera::gpu::create_device(tessera::gpu::api_from_environment());
  if (!device)
  {
    std::println(stderr, "{}", device.error());
    return 1;
  }
  std::println("{}", (*device)->name());
  return vio::run([&](vio::event_loop_t &loop) { return draw(loop, **device, options); });
}
