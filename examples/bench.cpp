// What the map costs, measured from tiles in a folder and with no network.
//
//   tessera_bench <folder> [build] [frame] [gpu] [travel] [memory]
//
// The folder is a cache of tessera's (%LOCALAPPDATA%\tessera\tiles): bodies, and what each is beside
// it. Without a name after it, all five are measured, in about a minute. Times are the least of
// several runs, as whatever else the machine does only ever adds; the percentiles are over tiles or
// frames.
//
// A tile the folder does not have is another one of its zoom, so every view has something to draw
// everywhere, and about as much as it would.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <new>
#include <print>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <vio/operation/sleep.h>
#include <vio/run.h>

#include <tessera/geometry.h>
#include <tessera/gpu/api.h>
#include <tessera/gpu/vulkan.h>
#include <tessera/map.h>

using namespace std::chrono_literals;

// ---- allocations, counted for each thread: a frame's are the loop's, whatever the workers do.
namespace
{
thread_local std::uint64_t allocations = 0;

void *allocate(std::size_t size)
{
  ++allocations;
  if (void *memory = std::malloc(size ? size : 1))
    return memory;
  throw std::bad_alloc();
}
} // namespace

void *operator new(std::size_t size)
{
  return allocate(size);
}
void *operator new[](std::size_t size)
{
  return allocate(size);
}
// Asked for by std::stable_sort; an address sanitizer has one of its own otherwise, which free is not for.
void *operator new(std::size_t size, const std::nothrow_t &) noexcept
{
  ++allocations;
  return std::malloc(size == 0 ? 1 : size);
}
void operator delete(void *memory) noexcept
{
  std::free(memory);
}
void operator delete[](void *memory) noexcept
{
  std::free(memory);
}
void operator delete(void *memory, std::size_t) noexcept
{
  std::free(memory);
}
void operator delete[](void *memory, std::size_t) noexcept
{
  std::free(memory);
}

namespace
{
namespace gpu = tessera::gpu;
using tessera::tile_id_t;
using bytes_t = std::vector<std::byte>;

double now()
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double at_part(std::vector<double> values, double part)
{
  if (values.empty())
    return 0;
  std::ranges::sort(values);
  return values[std::size_t(part * double(values.size() - 1) + 0.5)];
}

bytes_t read_file(const std::filesystem::path &path)
{
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  bytes_t out(file ? std::size_t(file.tellg()) : 0);
  file.seekg(0);
  file.read(reinterpret_cast<char *>(out.data()), std::streamsize(out.size()));
  return out;
}

struct by_place_t
{
  bool operator()(const tile_id_t &a, const tile_id_t &b) const
  {
    return std::tie(a.z, a.x, a.y) < std::tie(b.z, b.x, b.y);
  }
};
using tiles_t = std::map<tile_id_t, bytes_t, by_place_t>;

tiles_t read_folder(const std::filesystem::path &folder)
{
  tiles_t out;
  for (const auto &entry : std::filesystem::directory_iterator(folder))
  {
    if (entry.path().extension() != ".meta")
      continue;
    std::ifstream meta(entry.path());
    for (std::string line; std::getline(meta, line);)
    {
      if (!line.starts_with("key="))
        continue;
      // .../<z>/<x>/<y>.mvt
      const auto y = line.rfind('/');
      const auto x = line.rfind('/', y - 1);
      const auto z = line.rfind('/', x - 1);
      const tile_id_t id{std::uint8_t(std::atoi(line.c_str() + z + 1)), std::uint32_t(std::atoi(line.c_str() + x + 1)), std::uint32_t(std::atoi(line.c_str() + y + 1))};
      out[id] = read_file(std::filesystem::path(entry.path()).replace_extension(".body"));
    }
  }
  return out;
}

struct folder_source_t final : tessera::tile_source_t
{
  vio::event_loop_t &loop;
  const tiles_t &tiles;
  std::chrono::milliseconds slow{0};

  folder_source_t(vio::event_loop_t &loop_, const tiles_t &tiles_)
    : loop(loop_)
    , tiles(tiles_)
  {
  }
  [[nodiscard]] int zoom_most() const noexcept override
  {
    return 14;
  }
  vio::task_t<std::expected<bytes_t, vio::error_t>> fetch(tile_id_t id, vio::cancellation_t *cancel) override
  {
    if (const auto slept = co_await vio::sleep(loop, slow, cancel); !slept)
      co_return std::unexpected(slept.error());
    if (const auto it = tiles.find(id); it != tiles.end())
      co_return it->second;
    const auto from = tiles.lower_bound({id.z, 0, 0});
    const auto to = tiles.lower_bound({std::uint8_t(id.z + 1), 0, 0});
    const auto count = std::distance(from, to);
    if (count == 0)
      co_return bytes_t{};
    co_return std::next(from, std::ptrdiff_t((id.x * 7 + id.y * 13) % std::uint32_t(count)))->second;
  }
};

// Passes everything on and remembers the last frame's draws, so that some of them can be drawn alone.
struct recorder_t final : gpu::device_t
{
  explicit recorder_t(gpu::device_t &to_)
    : to(to_)
  {
  }
  [[nodiscard]] std::string name() const override
  {
    return to.name();
  }
  gpu::result_t<gpu::buffer_t> create_buffer(gpu::buffer_kind_t kind, std::span<const std::byte> data) override
  {
    return to.create_buffer(kind, data);
  }
  gpu::result_t<gpu::buffer_t> create_transient(gpu::buffer_kind_t kind, std::span<const std::byte> data) override
  {
    glyphs.assign(data.begin(), data.end());
    return to.create_transient(kind, data);
  }
  void destroy(gpu::buffer_t buffer) override
  {
    to.destroy(buffer);
  }
  gpu::result_t<gpu::texture_t> create_texture(gpu::extent_t extent) override
  {
    return to.create_texture(extent);
  }
  gpu::result_t<void> update(gpu::texture_t texture, gpu::region_t region, std::span<const std::uint8_t> data) override
  {
    return to.update(texture, region, data);
  }
  void destroy(gpu::texture_t texture) override
  {
    to.destroy(texture);
  }
  gpu::result_t<gpu::target_t> create_target(gpu::extent_t extent) override
  {
    return to.create_target(extent);
  }
  void destroy(gpu::target_t target) override
  {
    to.destroy(target);
  }
  gpu::result_t<void> render(gpu::target_t target, const std::array<float, 4> &background, std::span<const gpu::scene_draw_t> scene, std::span<const gpu::draw_t> frame) override
  {
    draws.assign(frame.begin(), frame.end());
    return to.render(target, background, scene, frame);
  }
  gpu::result_t<std::vector<std::uint8_t>> read(gpu::target_t target) override
  {
    return to.read(target);
  }
  [[nodiscard]] gpu::stats_t stats() const override
  {
    return to.stats();
  }

  gpu::device_t &to;
  std::vector<gpu::draw_t> draws;
  bytes_t glyphs; // the one transient a frame has
};

// ---- 1: tiles.

std::uint64_t mixed(std::uint64_t hash, std::span<const std::byte> bytes)
{
  for (const auto byte : bytes)
    hash = (hash ^ std::uint64_t(byte)) * 0x100000001b3;
  return hash;
}

struct built_t
{
  double seconds = 1e9;
  tessera::build_times_t times{1e9, 1e9, 1e9, 1e9, 1e9};
  std::uint64_t allocations = 0;
  std::uint64_t vertices = 0;
  std::uint64_t indices = 0;
  std::uint64_t segments = 0;
  std::uint64_t labels = 0;
  std::uint64_t bytes = 0;
  std::uint64_t kept = 0; // on the CPU, for labels
};

void measure_build(const tiles_t &tiles)
{
  const auto style = tessera::map_config_t().style;
  std::map<int, std::vector<built_t>> by_zoom;
  std::uint64_t hash = 0xcbf29ce484222325;
  for (const auto &[id, bytes] : tiles)
  {
    auto &built = by_zoom[id.z].emplace_back();
    for (int round = 0; round < 7; ++round)
    {
      tessera::build_times_t times;
      const auto before = allocations;
      const double start = now();
      const auto mesh = tessera::build_tile(bytes, style, &times);
      built.seconds = std::min(built.seconds, now() - start);
      built.allocations = allocations - before;
      for (const auto stage : {&tessera::build_times_t::read, &tessera::build_times_t::cut, &tessera::build_times_t::triangulate, &tessera::build_times_t::lines, &tessera::build_times_t::labels})
        built.times.*stage = std::min(built.times.*stage, times.*stage);
      if (round != 0 || !mesh)
        continue;
      built.vertices = mesh->vertices.size();
      built.indices = mesh->indices.size();
      built.segments = mesh->segments.size();
      built.labels = mesh->labels.size();
      built.bytes = mesh->gpu_bytes();
      built.kept = mesh->labels.capacity() * sizeof(tessera::tile_label_t);
      hash = mixed(mixed(mixed(hash, gpu::bytes_of(mesh->vertices)), gpu::bytes_of(mesh->indices)), gpu::bytes_of(mesh->segments));
      for (const auto &label : mesh->labels)
      {
        built.kept += label.points.capacity() * sizeof(gpu::fill_vertex_t) + (label.text.capacity() > 15 ? label.text.capacity() + 1 : 0);
        hash = mixed(mixed(hash, std::as_bytes(std::span(label.text))), std::as_bytes(std::span(label.points)));
      }
    }
  }
  std::println("\nbuilding tiles, ms a tile unless it says otherwise");
  std::println("{:>5} {:>5} {:>7} {:>7} {:>7} | {:>6} {:>6} {:>6} {:>6} {:>6} {:>6} | {:>8} {:>8} {:>8} {:>8} {:>7} {:>8}", "zoom", "tiles", "mean", "p50", "most", "read", "cut", "triang", "lines", "labels", "rest",
               "allocs", "vertices", "indices", "segments", "KB", "label KB");
  const auto row = [](const std::string &name, const std::vector<built_t> &all)
  {
    std::vector<double> seconds;
    built_t sum{.seconds = 0, .times = {}};
    for (const auto &one : all)
    {
      seconds.push_back(one.seconds * 1e3);
      sum.seconds += one.seconds;
      for (const auto stage : {&tessera::build_times_t::read, &tessera::build_times_t::cut, &tessera::build_times_t::triangulate, &tessera::build_times_t::lines, &tessera::build_times_t::labels})
        sum.times.*stage += one.times.*stage;
      for (const auto what : {&built_t::allocations, &built_t::vertices, &built_t::indices, &built_t::segments, &built_t::labels, &built_t::bytes, &built_t::kept})
        sum.*what += one.*what;
    }
    const double count = double(all.size());
    const auto ms = [&](double value) { return value * 1e3 / count; };
    const auto &t = sum.times;
    std::println("{:>5} {:>5} {:>7.2f} {:>7.2f} {:>7.2f} | {:>6.2f} {:>6.2f} {:>6.2f} {:>6.2f} {:>6.2f} {:>6.2f} | {:>8.0f} {:>8.0f} {:>8.0f} {:>8.0f} {:>7.0f} {:>8.1f}", name, all.size(), ms(sum.seconds),
                 at_part(seconds, 0.5), at_part(seconds, 1), ms(t.read), ms(t.cut), ms(t.triangulate), ms(t.lines), ms(t.labels), ms(sum.seconds - t.read - t.cut - t.triangulate - t.lines - t.labels),
                 double(sum.allocations) / count, double(sum.vertices) / count, double(sum.indices) / count, double(sum.segments) / count, double(sum.bytes) / 1e3 / count, double(sum.kept) / 1e3 / count);
  };
  std::vector<built_t> all;
  for (const auto &[zoom, some] : by_zoom)
  {
    row(std::to_string(zoom), some);
    all.insert(all.end(), some.begin(), some.end());
  }
  row("all", all);
  // Two builds that make the same of every tile say the same here.
  std::println("what they came to: {:016x}", hash);
}

// ---- views, and ways to move them.

tessera::view_t view_at(double zoom, gpu::extent_t size, double scale)
{
  tessera::view_t view{.center = tessera::to_world({59.9115, 10.7450}), .zoom = zoom, .size = size, .scale = scale};
  view.normalize();
  return view;
}

enum class motion_t
{
  still,
  pan,
  zoom,
  turn,
};
constexpr std::pair<motion_t, std::string_view> motions[] = {{motion_t::still, "still"}, {motion_t::pan, "pan"}, {motion_t::zoom, "zoom"}, {motion_t::turn, "turn"}};

tessera::view_t moved(tessera::view_t view, motion_t motion, int step)
{
  const tessera::pixel_t middle{view.size.width * 0.5, view.size.height * 0.5};
  if (motion == motion_t::pan)
    view.pan(-12 * view.scale * step, 5 * view.scale * step);
  else if (motion == motion_t::zoom)
    view.zoom_about(middle, view.zoom + 0.0125 * step);
  else if (motion == motion_t::turn)
    view.turn_about(middle, 0.02 * step);
  return view;
}

vio::task_t<tessera::frame_t> settle(vio::event_loop_t &loop, tessera::map_t &map, gpu::target_t target, tessera::view_t view)
{
  for (;;)
  {
    const auto frame = map.render(target, view);
    if (!frame)
    {
      std::println(stderr, "{}", frame.error());
      std::exit(1);
    }
    if (frame->missing == 0)
      co_return *frame;
    (void)co_await vio::sleep(loop, 1ms);
  }
}

// ---- 2: frames on the CPU, with every tile there.

vio::task_t<void> measure_frames(vio::event_loop_t &loop, gpu::device_t &device, const tiles_t &tiles)
{
  constexpr int steps = 60;
  constexpr int passes = 7;
  folder_source_t source(loop, tiles);
  auto map = tessera::map_t::create(loop, device, source);
  // Two, in turn: the map leaves a picture that would come out the same as it is.
  const auto target = device.create_target({1100, 750});
  const auto other = device.create_target({1100, 750});
  const auto tiny = device.create_target({16, 16});
  if (!map || !target || !other || !tiny || !device.render(*tiny, {}, {}))
    std::exit(1);
  std::println("\na frame on the CPU at 1100x750, us: p50 / p99 of the frames of each motion");
  std::println("{:>5} {:>6} {:>13} | {:>11} {:>11} {:>11} {:>11} | {:>12} {:>6} {:>6} {:>6}", "zoom", "motion", "all", "tiles", "draws", "labels", "device", "allocs", "tiles", "draws", "names");
  for (const double zoom : {5.5, 8.5, 11.5, 14.2, 16.0})
  {
    for (const auto &[motion, name] : motions)
    {
      struct step_t
      {
        double all = 1e9, tiles = 1e9, draws = 1e9, labels = 1e9, render = 1e9, allocated = 1e9;
      };
      std::vector<step_t> least(steps);
      tessera::frame_t last;
      const auto start = view_at(zoom, {1100, 750}, 1);
      for (int step = 0; step < steps; ++step)
        (void)co_await settle(loop, **map, *target, moved(start, motion, step));
      for (int pass = 0; pass < passes; ++pass)
      {
        for (int step = 0; step < steps; ++step)
        {
          // A frame waits for the GPU when it is too far behind, which is no work of the CPU's: so let
          // it finish.
          (void)device.read(*tiny);
          const auto before = allocations;
          const double began = now();
          const auto frame = (*map)->render(step % 2 == 0 ? *target : *other, moved(start, motion, step));
          const double all = now() - began;
          const auto allocated = allocations - before;
          if (!frame)
            std::exit(1);
          last = *frame;
          auto &best = least[std::size_t(step)];
          best.all = std::min(best.all, all);
          best.tiles = std::min(best.tiles, last.times.tiles);
          best.draws = std::min(best.draws, last.times.draws);
          best.labels = std::min(best.labels, last.times.labels);
          best.render = std::min(best.render, last.times.render);
          best.allocated = std::min(best.allocated, double(allocated));
        }
      }
      const auto both = [&](double step_t::*what, double by)
      {
        std::vector<double> values;
        for (const auto &step : least)
          values.push_back(step.*what * by);
        return std::format("{:.0f}/{:.0f}", at_part(values, 0.5), at_part(values, 0.99));
      };
      std::println("{:>5} {:>6} {:>13} | {:>11} {:>11} {:>11} {:>11} | {:>12} {:>6} {:>6} {:>6}", zoom, name, both(&step_t::all, 1e6), both(&step_t::tiles, 1e6), both(&step_t::draws, 1e6), both(&step_t::labels, 1e6),
                   both(&step_t::render, 1e6), both(&step_t::allocated, 1), last.tiles, last.draws, last.labels);
    }
  }
  co_await (*map)->close();
}

// ---- 3: frames on the GPU.

vio::task_t<void> measure_gpu(vio::event_loop_t &loop, const tiles_t &tiles)
{
  auto vulkan = gpu::create_vulkan_device(gpu::vulkan_config_t{.measure = true});
  if (!vulkan)
  {
    std::println("\nno times from the GPU: {}", vulkan.error());
    co_return;
  }
  recorder_t device(**vulkan);
  folder_source_t source(loop, tiles);
  auto map = tessera::map_t::create(loop, device, source);
  if (!map)
    std::exit(1);
  std::println("\na frame on the GPU ({}), ms: the least and the median of 40", device.name());
  std::println("{:>10} {:>5} {:>7} {:>15} {:>9} {:>9} {:>9} {:>7}", "size", "zoom", "draws", "ms", "vertices", "triangles", "fragments", "a pixel");
  for (const auto &[size, scale] : {std::pair(gpu::extent_t{1100, 750}, 1.0), std::pair(gpu::extent_t{3840, 2160}, 2.0)})
  {
    const auto target = device.create_target(size);
    if (!target)
      std::exit(1);
    for (const double zoom : {5.5, 8.5, 11.5, 14.2, 16.0})
    {
      (void)co_await settle(loop, **map, *target, view_at(zoom, size, scale));
      const auto draws = device.draws;
      const auto glyphs = device.glyphs;
      const auto only = [&](std::string_view name, auto &&wanted)
      {
        std::vector<gpu::draw_t> some;
        std::ranges::copy_if(draws, std::back_inserter(some), wanted);
        std::vector<double> times;
        for (int i = 0; i < 40; ++i)
        {
          for (auto &draw : some)
          {
            if (draw.type == gpu::draw_type_t::glyph)
              draw.vertices = *(*vulkan)->create_transient(gpu::buffer_kind_t::vertex, glyphs);
          }
          if (!(*vulkan)->render(*target, {1, 1, 1, 1}, some))
            std::exit(1);
          // Its measures are read when its turn in the ring comes round again.
          if (i >= 3)
            times.push_back((*vulkan)->measured().seconds * 1e3);
        }
        const auto measured = (*vulkan)->measured();
        const double pixels = double(size.width) * size.height;
        std::println("{:>10} {:>5} {:>7} {:>7.3f} {:>7.3f} {:>9} {:>9} {:>9} {:>7.2f}", std::format("{}x{}", size.width, size.height), zoom, name, at_part(times, 0), at_part(times, 0.5), measured.vertices,
                     measured.triangles, measured.fragments, double(measured.fragments) / pixels);
      };
      only("none", [](const auto &) { return false; });
      only("fills", [](const auto &draw) { return draw.type == gpu::draw_type_t::fill; });
      only("lines", [](const auto &draw) { return draw.type == gpu::draw_type_t::line; });
      only("glyphs", [](const auto &draw) { return draw.type == gpu::draw_type_t::glyph; });
      only("all", [](const auto &) { return true; });
    }
    device.destroy(*target);
  }
  co_await (*map)->close();
}

// ---- 4: moving over what is not loaded, sixty frames a second and 40 ms for a tile to come.

vio::task_t<void> measure_travel(vio::event_loop_t &loop, gpu::device_t &device, const tiles_t &tiles)
{
  struct journey_t
  {
    std::string_view name;
    double from;
    double to;
    double pan; // pixels a frame
  };
  constexpr journey_t journeys[] = {{"pan at 14.2", 14.2, 14.2, 14}, {"pan at 8.5", 8.5, 8.5, 14}, {"fling at 8.5", 8.5, 8.5, 70}, {"zoom 6 to 15", 6, 15, 0}, {"zoom 15 to 6", 15, 6, 0}};
  constexpr int frames = 180;
  std::println("\ntravelling with nothing loaded, 3 s each at 1100x750; ms of the loop's time a frame");
  std::println("{:>14} {:>6} {:>6} {:>6} {:>7} | {:>6} {:>7} {:>9} {:>8} | {:>9} {:>9}", "", "p50", "p90", "p99", "most", "built", "waiting", "at an end", "MB kept", "most send", "names");
  for (const auto &journey : journeys)
  {
    folder_source_t source(loop, tiles);
    source.slow = 40ms;
    auto map = tessera::map_t::create(loop, device, source);
    const auto target = device.create_target({1100, 750});
    if (!map || !target)
      std::exit(1);
    std::vector<double> times;
    double most_upload = 0;
    double most_labels = 0;
    int waiting = 0;
    tessera::frame_t frame;
    const auto view_of = [&](int i)
    {
      auto view = view_at(journey.from + (journey.to - journey.from) * std::min(1.0, i / double(frames - 1)), {1100, 750}, 1);
      view.pan(-journey.pan * i, 0);
      return view;
    };
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; ++i)
    {
      const auto due = start + std::chrono::microseconds(16667) * i;
      while (std::chrono::steady_clock::now() < due)
        (void)co_await vio::sleep(loop, 1ms);
      const double began = now();
      const auto drawn = (*map)->render(*target, view_of(i));
      times.push_back((now() - began) * 1e3);
      if (!drawn)
        std::exit(1);
      frame = *drawn;
      most_upload = std::max(most_upload, frame.times.upload * 1e3);
      most_labels = std::max(most_labels, frame.times.labels * 1e3);
      waiting += frame.missing > 0 ? 1 : 0;
    }
    const auto built = frame.built;
    const double end = now();
    frame = co_await settle(loop, **map, *target, view_of(frames - 1));
    std::println("{:>14} {:>6.2f} {:>6.2f} {:>6.2f} {:>7.2f} | {:>6} {:>7} {:>6.0f} ms {:>8.1f} | {:>9.2f} {:>9.2f}", journey.name, at_part(times, 0.5), at_part(times, 0.9), at_part(times, 0.99), at_part(times, 1),
                 built, waiting, (now() - end) * 1e3, double(frame.gpu_bytes) / 1e6, most_upload, most_labels);
    co_await (*map)->close();
    device.destroy(*target);
  }
}

// ---- 5: memory.

void measure_memory(gpu::device_t &device, const tiles_t &tiles)
{
  const auto style = tessera::map_config_t().style;
  const auto before = device.stats();
  std::vector<gpu::buffer_t> buffers;
  for (const auto &[id, bytes] : tiles)
  {
    const auto mesh = tessera::build_tile(bytes, style);
    if (!mesh)
      continue;
    const auto send = [&](gpu::buffer_kind_t kind, std::span<const std::byte> data)
    {
      if (data.empty())
        return;
      if (const auto made = device.create_buffer(kind, data))
        buffers.push_back(*made);
    };
    send(gpu::buffer_kind_t::vertex, gpu::bytes_of(mesh->vertices));
    send(gpu::buffer_kind_t::index, gpu::bytes_of(mesh->indices));
    send(gpu::buffer_kind_t::vertex, gpu::bytes_of(mesh->segments));
  }
  const auto after = device.stats();
  std::println("\nevery tile of the folder on the GPU: {} tiles in {} buffers, {:.1f} MB, in {} blocks", tiles.size(), buffers.size(), double(after.buffer_bytes - before.buffer_bytes) / 1e6,
               after.memory_blocks - before.memory_blocks);
  for (const auto buffer : buffers)
    device.destroy(buffer);
}
} // namespace

int main(int argc, char **argv)
{
  if (argc < 2)
  {
    std::println(stderr, "tessera_bench <folder> [build] [frame] [gpu] [travel] [memory]");
    return 2;
  }
  const auto tiles = read_folder(argv[1]);
  if (tiles.empty())
  {
    std::println(stderr, "no tiles in {}", argv[1]);
    return 1;
  }
  const std::set<std::string_view> asked(argv + 2, argv + argc);
  const auto wanted = [&](std::string_view what) { return asked.empty() || asked.contains(what); };
  if (wanted("build"))
    measure_build(tiles);
  if (wanted("gpu"))
    vio::run([&](vio::event_loop_t &loop) { return measure_gpu(loop, tiles); });
  auto device = gpu::create_device(gpu::api_from_environment());
  if (!device)
  {
    std::println(stderr, "{}", device.error());
    return 1;
  }
  if (wanted("frame"))
    vio::run([&](vio::event_loop_t &loop) { return measure_frames(loop, **device, tiles); });
  if (wanted("travel"))
    vio::run([&](vio::event_loop_t &loop) { return measure_travel(loop, **device, tiles); });
  if (wanted("memory"))
    measure_memory(**device, tiles);
  return 0;
}
