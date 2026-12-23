#include "tessera/map.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <coroutine>
#include <deque>
#include <format>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <vio/cancellation.h>
#include <vio/operation/sleep.h>
#include <vio/operation/work.h>
#include <vio/thread_pool.h>

#include "tessera/geometry.h"
#include "tessera/labels.h"
#include "tessera/quadtree.h"
#include "tessera/text.h"
#if defined(__EMSCRIPTEN__)
#include "tile_workers.h"
#endif

namespace tessera
{
namespace
{
// A tile on the GPU.
struct tile_t
{
  gpu::buffer_t vertices;
  gpu::buffer_t indices;
  gpu::buffer_t segments;
  std::vector<range_t> shapes;
  std::vector<tile_label_t> labels;
  std::uint64_t bytes = 0;
  std::uint64_t used = 0; // the last frame that drew or wanted it
};

struct arrival_t
{
  tile_id_t id;
  std::shared_ptr<tile_mesh_t> mesh;
};
} // namespace

struct map_t::impl_t
{
  impl_t(vio::event_loop_t &loop_, gpu::device_t &device_, tile_source_t &source_, map_config_t config_)
    : loop(loop_)
    , device(device_)
    , source(source_)
    , config(std::move(config_))
    , style(std::make_shared<const style_t>(std::move(config.style)))
    , pool(std::clamp(std::thread::hardware_concurrency() / 2, 1u, std::uint32_t(std::max(1, config.loads_most))))
  {
  }

  vio::event_loop_t &loop;
  gpu::device_t &device;
  tile_source_t &source;
  map_config_t config;
  // Shared with the workers: a tile is cut up for the style there was when it was asked for.
  std::shared_ptr<const style_t> style;
  std::unique_ptr<text_engine_t> text;
  gpu::texture_t glyphs;
  std::function<void()> changed;

  quadtree_t<tile_t> tiles;
  std::uint64_t tile_bytes = 0;
  std::uint64_t frame = 0;

  // What the last picture shows and where it is, while nothing has come that would change it.
  struct shown_t
  {
    gpu::target_t target;
    view_t view;
    frame_t frame;
  };
  std::optional<shown_t> shown;

  std::vector<placed_tile_t> wanted;
  std::deque<arrival_t> arrived; // built, and not yet sent to the GPU
  // From when a tile is asked for until it is in `tiles`, or may be asked for again.
  std::unordered_set<tile_id_t> busy;
  std::unordered_map<tile_id_t, int> failures;
  std::uint32_t failed = 0;
  std::string failure;
  std::uint32_t made = 0;
  // Goes up with every style that needs other tiles: what was asked for before is dropped.
  std::uint32_t epoch = 0;

  int loading = 0; // counts against loads_most
  int running = 0; // what close() waits for: coroutines, and calls the loop has yet to make
  bool closing = false;
  vio::cancellation_t cancel;
  std::coroutine_handle<> closer;
#if defined(__EMSCRIPTEN__)
  tile_workers_t workers{loop}; // the pool has no threads there
#endif
  vio::thread_pool_t pool; // last, so that its threads are gone before anything they use

  // Start on what is wanted and not here, the nearest to the middle first. What was wanted and no
  // longer is was never started, so a quick pan does not leave a queue behind it.
  void load_more()
  {
    for (const auto &[id, wrap] : wanted)
    {
      if (closing || loading >= config.loads_most)
        return;
      if (!tiles.find(id) && !busy.contains(id))
        load(id);
    }
  }

  vio::detached_task_t load(tile_id_t id)
  {
    busy.insert(id);
    ++loading;
    ++running;
    const auto mine = epoch;
    const auto look = style;
    std::shared_ptr<tile_mesh_t> mesh;
    std::string why;
    auto bytes = co_await source.fetch(id, &cancel);
    if (bytes && !closing)
    {
      const auto data = std::make_shared<const std::vector<std::byte>>(std::move(*bytes));
#if defined(__EMSCRIPTEN__)
      mesh = co_await workers.build(data, look);
      if (!mesh)
        why = "a tile that cannot be read";
#else
      std::vector<std::function<std::expected<std::shared_ptr<tile_mesh_t>, vio::error_t>()>> work;
      work.emplace_back(
        [data, look]() -> std::expected<std::shared_ptr<tile_mesh_t>, vio::error_t>
        {
          auto built = build_tile(*data, *look);
          if (!built)
            return std::unexpected(vio::error_t{.code = -1, .msg = built.error()});
          return std::make_shared<tile_mesh_t>(std::move(*built));
        });
      auto built = co_await vio::schedule_work<std::shared_ptr<tile_mesh_t>>(loop, pool, std::move(work));
      if (built.front())
        mesh = std::move(*built.front());
      else
        why = built.front().error().msg;
#endif
    }
    else if (!bytes)
    {
      why = bytes.error().msg;
    }
    --loading;
    // For another style too: its tiles could not be asked for while these were on their way.
    load_more();
    if (mine == epoch && !closing)
    {
      if (mesh)
      {
        failures.erase(id);
        ++made;
        arrived.push_back({id, std::move(mesh)});
        if (changed)
          changed();
      }
      else
      {
        ++failed;
        failure = std::format("{}/{}/{}: {}", id.z, id.x, id.y, why);
        // Asked for again after a while, longer each time.
        const int times = std::min(failures[id]++, 6);
        (void)co_await vio::sleep(loop, std::chrono::seconds(1 << times), &cancel);
        if (mine == epoch && !closing)
        {
          busy.erase(id);
          load_more();
        }
      }
    }
    finish();
  }

  // One less of what close() waits for.
  void finish()
  {
    --running;
    if (running == 0 && closer)
      std::exchange(closer, {}).resume();
  }

  void release(tile_t &tile)
  {
    device.destroy(tile.vertices);
    device.destroy(tile.indices);
    device.destroy(tile.segments);
    tile_bytes -= tile.bytes;
  }

  std::expected<void, std::string> upload(arrival_t &arrival)
  {
    auto &mesh = *arrival.mesh;
    tile_t tile{.vertices = {}, .indices = {}, .segments = {}, .shapes = std::move(mesh.shapes), .labels = std::move(mesh.labels), .bytes = mesh.gpu_bytes(), .used = frame};
    const auto make = [&](gpu::buffer_t &buffer, gpu::buffer_kind_t kind, std::span<const std::byte> data) -> std::expected<void, std::string>
    {
      if (data.empty())
        return {};
      auto made = device.create_buffer(kind, data);
      if (!made)
        return std::unexpected(made.error());
      buffer = *made;
      return {};
    };
    tile_bytes += tile.bytes;
    auto sent = make(tile.vertices, gpu::buffer_kind_t::vertex, gpu::bytes_of(mesh.vertices));
    if (sent)
      sent = make(tile.indices, gpu::buffer_kind_t::index, gpu::bytes_of(mesh.indices));
    if (sent)
      sent = make(tile.segments, gpu::buffer_kind_t::vertex, gpu::bytes_of(mesh.segments));
    if (!sent)
    {
      release(tile);
      return sent;
    }
    tiles.insert(arrival.id, std::move(tile));
    return {};
  }

  std::expected<void, std::string> upload_arrived()
  {
    std::uint64_t sent = 0;
    while (!arrived.empty() && (sent == 0 || sent + arrived.front().mesh->gpu_bytes() <= config.upload_bytes))
    {
      auto arrival = std::move(arrived.front());
      arrived.pop_front();
      busy.erase(arrival.id);
      // Counted as something even when it is empty, so that a run of those ends as well.
      sent += arrival.mesh->gpu_bytes() + 1;
      if (auto ok = upload(arrival); !ok)
        return ok;
    }
    if (!arrived.empty())
    {
      // The rest next frame, which something has to ask for. close() waits for this too: it is
      // about the map, and the map may go before the loop comes to it.
      ++running;
      loop.run_in_loop(
        [this]
        {
          if (changed)
            changed();
          finish();
        });
    }
    return {};
  }

  // Let go of what was used longest ago, never of what this frame used.
  void trim()
  {
    if (tile_bytes <= config.gpu_bytes)
      return;
    std::vector<std::pair<std::uint64_t, tile_id_t>> old;
    tiles.each(
      [&](tile_id_t id, const tile_t &tile)
      {
        if (tile.used != frame)
          old.emplace_back(tile.used, id);
      });
    std::ranges::sort(old, {}, &std::pair<std::uint64_t, tile_id_t>::first);
    for (const auto &[used, id] : old)
    {
      if (tile_bytes <= config.gpu_bytes)
        return;
      release(*tiles.find(id));
      tiles.erase(id);
    }
  }

  // How a tile's units become pixels. All that is large is taken care of here, in doubles: what a
  // shader is given is where the tile is on the picture, so a street is as steady at zoom 20 as a
  // continent is at 2.
  static gpu::constants_t place(const view_t &view, const stand_in_t &tile)
  {
    gpu::constants_t out;
    const double size = std::exp2(-tile.tile.z);
    const double unit = size * view.world_pixels() / tile_units;
    const double c = std::cos(view.bearing) * unit;
    const double s = std::sin(view.bearing) * unit;
    out.matrix[0] = float(c);
    out.matrix[1] = float(s);
    out.matrix[2] = float(-s);
    out.matrix[3] = float(c);
    const auto corner = view.to_pixel({tile.tile.x * size + tile.wrap, tile.tile.y * size});
    out.offset[0] = float(corner.x);
    out.offset[1] = float(corner.y);
    if (tile.area != tile.tile)
    {
      const int levels = tile.area.z - tile.tile.z;
      const float side = float(tile_units) / float(1 << levels);
      out.clip[0] = float(tile.area.x - (tile.tile.x << levels)) * side;
      out.clip[1] = float(tile.area.y - (tile.tile.y << levels)) * side;
      out.clip[2] = out.clip[0] + side;
      out.clip[3] = out.clip[1] + side;
    }
    return out;
  }

  std::expected<frame_t, std::string> render(gpu::target_t target, const view_t &view)
  {
    if (shown && arrived.empty() && shown->target.id == target.id && shown->view == view)
    {
      shown->frame.times = {};
      shown->frame.failed = failed;
      return shown->frame;
    }
    shown.reset();
    ++frame;
    frame_t out;
    auto last = std::chrono::steady_clock::now();
    const auto lap = [&](double &into)
    {
      const auto now = std::chrono::steady_clock::now();
      into += std::chrono::duration<double>(now - last).count();
      last = now;
    };
    wanted = cover(view, source.zoom_most());
    lap(out.times.tiles);
    if (auto sent = upload_arrived(); !sent)
      return std::unexpected(sent.error());
    lap(out.times.upload);
    load_more();

    const auto places = stand_ins(tiles, wanted);
    struct drawn_t
    {
      const tile_t *tile;
      gpu::constants_t constants;
    };
    std::vector<drawn_t> drawn;
    std::vector<label_tile_t> named;
    lap(out.times.tiles);
    out.wanted = wanted.size();
    for (const auto &[id, wrap] : wanted)
      out.missing += tiles.find(id) ? 0 : 1;
    for (const auto &place_of : places)
    {
      auto *tile = tiles.find(place_of.tile);
      tile->used = frame;
      drawn.push_back({tile, place(view, place_of)});
      named.push_back({tile->labels, place_of});
    }

    // By layer and then by tile: a road's edge is never on top of the road it meets next door.
    std::vector<gpu::draw_t> draws;
    for (const auto &layer : style->layers)
    {
      if (view.zoom < layer.zoom_from || view.zoom >= layer.zoom_to)
        continue;
      const bool line = style->shapes[layer.shape].kind == shape_kind_t::line;
      const float width = line ? (layer.width.at(view.zoom) + 2 * layer.edge) * float(view.scale) : 0;
      const float opacity = layer.fade > 0 ? float(std::clamp((view.zoom - layer.zoom_from) / layer.fade, 0.0, 1.0)) : 1.0f;
      const float shift = layer.shift.at(view.zoom) * float(view.scale);
      for (const auto &[tile, constants] : drawn)
      {
        const auto &range = tile->shapes[layer.shape];
        if (range.count == 0)
          continue;
        auto &draw = draws.emplace_back(gpu::draw_t{.type = line ? gpu::draw_type_t::line : gpu::draw_type_t::fill,
                                                    .vertices = line ? tile->segments : tile->vertices,
                                                    .indices = line ? gpu::buffer_t{} : tile->indices,
                                                    .first = range.first,
                                                    .count = range.count,
                                                    .texture = {},
                                                    .constants = constants});
        std::ranges::copy(layer.color, draw.constants.color);
        draw.constants.color[3] *= opacity;
        draw.constants.soft = layer.soft * float(view.scale);
        draw.constants.form = float(layer.form);
        draw.constants.offset[0] += shift;
        draw.constants.offset[1] += shift;
        draw.constants.width = width;
        draw.constants.dash = layer.dash * float(view.scale);
        draw.constants.gap = layer.gap * float(view.scale);
      }
    }

    lap(out.times.draws);
    const auto labels = place_labels(view, *style, named, *text);
    if (!labels.plates.empty())
    {
      std::vector<gpu::line_segment_t> segments;
      for (const auto &plate : labels.plates)
        segments.push_back(plate.line);
      auto buffer = device.create_transient(gpu::buffer_kind_t::vertex, gpu::bytes_of(segments));
      if (!buffer)
        return std::unexpected(buffer.error());
      // Those that look the same follow each other, and are one draw.
      for (std::size_t i = 0; i < segments.size(); ++i)
      {
        const auto &plate = labels.plates[i];
        if (i > 0 && plate.color == labels.plates[i - 1].color && plate.width == labels.plates[i - 1].width)
        {
          ++draws.back().count;
          continue;
        }
        auto &draw = draws.emplace_back();
        draw.type = gpu::draw_type_t::line;
        draw.vertices = *buffer;
        draw.first = std::uint32_t(i);
        draw.count = 1;
        draw.constants.matrix[0] = draw.constants.matrix[3] = 1.0f / plate_t::units;
        std::ranges::copy(plate.color, draw.constants.color);
        draw.constants.width = plate.width;
      }
    }
    if (!labels.glyphs.empty())
    {
      if (auto sent = text->upload(device, glyphs); !sent)
        return std::unexpected(sent.error());
      auto buffer = device.create_transient(gpu::buffer_kind_t::vertex, gpu::bytes_of(labels.glyphs));
      if (!buffer)
        return std::unexpected(buffer.error());
      auto &draw = draws.emplace_back();
      draw.type = gpu::draw_type_t::glyph;
      draw.vertices = *buffer;
      draw.count = std::uint32_t(labels.glyphs.size());
      draw.texture = glyphs;
      draw.constants.spread = float(text_engine_t::spread_texels);
      draw.constants.atlas[0] = float(text_engine_t::atlas_extent.width);
      draw.constants.atlas[1] = float(text_engine_t::atlas_extent.height);
    }
    lap(out.times.labels);
    if (auto done = device.render(target, style->background, draws); !done)
      return std::unexpected(done.error());
    lap(out.times.render);
    trim();

    out.tiles = places.size();
    out.draws = draws.size();
    out.labels = labels.labels;
    out.kept = tiles.size();
    out.gpu_bytes = tile_bytes;
    out.failed = failed;
    out.built = made;
    shown = {target, view, out};
    return out;
  }

  void forget_tiles()
  {
    ++epoch;
    shown.reset();
    tiles.each([&](tile_id_t, tile_t &tile) { release(tile); });
    tiles = {};
    arrived.clear();
    busy.clear();
    failures.clear();
  }
};

map_t::map_t() = default;

map_t::~map_t()
{
  _impl->forget_tiles();
  _impl->device.destroy(_impl->glyphs);
}

std::expected<std::unique_ptr<map_t>, std::string> map_t::create(vio::event_loop_t &loop, gpu::device_t &device, tile_source_t &source, map_config_t config)
{
  auto text = text_engine_t::create();
  if (!text)
    return std::unexpected(text.error());
  auto glyphs = device.create_texture(text_engine_t::atlas_extent);
  if (!glyphs)
    return std::unexpected(glyphs.error());
  std::unique_ptr<map_t> map(new map_t());
  map->_impl = std::make_unique<impl_t>(loop, device, source, std::move(config));
  map->_impl->text = std::move(*text);
  map->_impl->glyphs = *glyphs;
  return map;
}

std::expected<frame_t, std::string> map_t::render(gpu::target_t target, const view_t &view)
{
  return _impl->render(target, view);
}

const std::string &map_t::last_failure() const noexcept
{
  return _impl->failure;
}

void map_t::on_change(std::function<void()> changed)
{
  _impl->changed = std::move(changed);
}

void map_t::set_style(style_t style)
{
  const bool keep = same_tiles(*_impl->style, style);
  _impl->shown.reset();
  _impl->style = std::make_shared<const style_t>(std::move(style));
  if (!keep)
    _impl->forget_tiles();
}

vio::task_t<void> map_t::close()
{
  struct wait_t
  {
    impl_t &impl;
    [[nodiscard]] bool await_ready() const noexcept
    {
      return impl.running == 0;
    }
    void await_suspend(std::coroutine_handle<> handle) const noexcept
    {
      impl.closer = handle;
    }
    void await_resume() const noexcept
    {
    }
  };
  _impl->closing = true;
  _impl->changed = nullptr;
  _impl->cancel.cancel();
  co_await wait_t{*_impl};
}
} // namespace tessera
