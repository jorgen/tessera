#include "relief_store.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <utility>

#include <vio/operation/work.h>

namespace tessera
{
namespace
{
constexpr int loads_most = 4;
constexpr std::uint64_t bytes_most = 512u << 20;
// About as many points as a tile has pixels when it is drawn, if a point is some pixels large.
constexpr std::size_t ground_samples = 60'000;
constexpr std::size_t site_samples = 400'000;

template <typename T>
vio::task_t<std::shared_ptr<T>> on_pool(vio::event_loop_t &loop, vio::thread_pool_t &pool, std::function<std::shared_ptr<T>()> make)
{
  std::vector<std::function<std::expected<std::shared_ptr<T>, vio::error_t>()>> work;
  work.emplace_back([make = std::move(make)]() -> std::expected<std::shared_ptr<T>, vio::error_t> { return make(); });
  auto made = co_await vio::schedule_work<std::shared_ptr<T>>(loop, pool, std::move(work));
  co_return made.front() ? std::move(*made.front()) : nullptr;
}
} // namespace

relief_store_t::relief_store_t(vio::event_loop_t &loop, gpu::device_t &device, survey_t &survey, vio::thread_pool_t &pool, jobs_t &jobs, vio::cancellation_t &cancel, std::function<void()> changed)
  : _loop(loop)
  , _device(device)
  , _survey(survey)
  , _pool(pool)
  , _jobs(jobs)
  , _cancel(cancel)
  , _changed(std::move(changed))
  , _bounds(survey.bounds())
{
  // From where all of it is some hundred pixels across. Further away it is as good as level.
  const double across = std::max({_bounds.high.x - _bounds.low.x, _bounds.high.y - _bounds.low.y, 1e-9});
  _first = std::clamp(int(std::floor(-std::log2(across))) - 2, 0, zoom_most);
}

relief_store_t::~relief_store_t()
{
  _ground.each([&](tile_id_t, ground_t &tile) { release(tile); });
  _sites.each([&](tile_id_t, site_t &tile) { release(tile); });
}

bool relief_store_t::reaches(tile_id_t tile) const noexcept
{
  const double size = std::exp2(-tile.z);
  return tile.z >= _first && tile.x * size < _bounds.high.x && (tile.x + 1) * size > _bounds.low.x && tile.y * size < _bounds.high.y && (tile.y + 1) * size > _bounds.low.y;
}

void relief_store_t::add_site(tile_id_t tile, outlines_t outlines)
{
  if (_stopped || !reaches(tile) || _sites.find(tile))
    return;
  _sites.insert(tile, {.outlines = std::make_shared<const outlines_t>(std::move(outlines))});
  load_site(tile);
}

std::size_t relief_store_t::want(std::uint64_t frame, std::span<const placed_tile_t> ground, int site_zoom, const std::function<bool(tile_id_t)> &without)
{
  std::size_t missing = 0;
  for (const auto &[id, wrap] : ground)
  {
    if (!reaches(id))
      continue;
    // Down from the first: each is made from the one before.
    std::shared_ptr<const relief_t> parent;
    for (int z = _first; z <= id.z; ++z)
    {
      const auto at = id.ancestor(id.z - z);
      if (auto *tile = _ground.find(at))
      {
        tile->used = frame;
        parent = tile->shape;
        continue;
      }
      if (_failed.contains(at))
        break;
      ++missing;
      if (_stopped || _busy.contains(at) || _loading >= loads_most)
        break;
      std::shared_ptr<const footprints_t> footprints;
      if (z >= site_zoom)
      {
        const auto over = at.ancestor(z - site_zoom);
        if (const auto *site = _sites.find(over))
          footprints = site->footprints;
        if (!footprints && !without(over))
          break;
      }
      load_ground(at, std::move(parent), std::move(footprints));
      break;
    }
  }
  return missing;
}

vio::detached_task_t relief_store_t::load_ground(tile_id_t tile, std::shared_ptr<const relief_t> parent, std::shared_ptr<const footprints_t> footprints)
{
  _busy.insert(tile);
  ++_loading;
  _jobs.start();
  auto samples = co_await _survey.sample(tile, relief_margin, ground_samples, &_cancel);
  std::shared_ptr<relief_t> made;
  if (samples && !_stopped)
  {
    made = co_await on_pool<relief_t>(_loop, _pool, [tile, samples = std::make_shared<std::vector<sample_t>>(std::move(*samples)), parent, footprints, bounds = _bounds]
                                      { return std::make_shared<relief_t>(build_relief(tile, *samples, parent.get(), bounds, footprints.get())); });
  }
  --_loading;
  _busy.erase(tile);
  if (!_stopped)
  {
    ground_t out;
    if (made && send(out.vertices, gpu::buffer_kind_t::vertex, gpu::bytes_of(made->vertices), out.bytes) && send(out.points, gpu::buffer_kind_t::vertex, gpu::bytes_of(made->points), out.bytes))
    {
      out.plants = made->plants;
      out.others = made->others;
      out.buildings = std::uint32_t(made->points.size()) - made->plants - made->others;
      // The heights are asked for again; the rest is on the GPU.
      made->vertices = {};
      made->points = {};
      raise(made->low, made->high);
      out.shape = std::move(made);
      _bytes += out.bytes;
      _ground.insert(tile, std::move(out));
    }
    else
    {
      release(out);
      _failed.insert(tile);
      if (!samples)
        _failure = std::format("heights of {}/{}/{}: {}", tile.z, tile.x, tile.y, samples.error().msg);
    }
    came();
  }
  _jobs.finish();
}

vio::detached_task_t relief_store_t::load_site(tile_id_t tile)
{
  _jobs.start();
  _sites.find(tile)->loading = true;
  const auto outlines = _sites.find(tile)->outlines;
  // First what the ground waits for.
  if (!_sites.find(tile)->footprints)
  {
    auto footprints = co_await on_pool<const footprints_t>(_loop, _pool, [tile, outlines] { return std::make_shared<const footprints_t>(tile, *outlines); });
    if (!_stopped)
    {
      _sites.find(tile)->footprints = std::move(footprints);
      came();
    }
  }
  if (!_stopped)
  {
    auto samples = co_await _survey.sample(tile, relief_margin, site_samples, &_cancel);
    std::shared_ptr<solids_t> made;
    if (samples && !_stopped)
    {
      made = co_await on_pool<solids_t>(_loop, _pool, [tile, outlines, samples = std::make_shared<std::vector<sample_t>>(std::move(*samples)), bounds = _bounds]
                                        { return std::make_shared<solids_t>(build_solids(tile, *outlines, *samples, bounds)); });
    }
    if (!_stopped)
    {
      auto &site = *_sites.find(tile);
      if (made && send(site.vertices, gpu::buffer_kind_t::vertex, gpu::bytes_of(made->vertices), site.bytes) && send(site.indices, gpu::buffer_kind_t::index, gpu::bytes_of(made->indices), site.bytes))
      {
        site.count = std::uint32_t(made->indices.size());
        site.heights = {made->low, made->high};
        raise(made->low, made->high);
      }
      else if (!samples)
      {
        _failure = std::format("buildings of {}/{}/{}: {}", tile.z, tile.x, tile.y, samples.error().msg);
      }
      _bytes += site.bytes;
      site.ready = true;
      site.loading = false;
      came();
    }
  }
  _jobs.finish();
}

bool relief_store_t::send(gpu::buffer_t &buffer, gpu::buffer_kind_t kind, std::span<const std::byte> bytes, std::uint64_t &count)
{
  if (bytes.empty())
    return true;
  auto made = _device.create_buffer(kind, bytes);
  if (!made)
  {
    _failure = made.error();
    return false;
  }
  buffer = *made;
  count += bytes.size();
  return true;
}

void relief_store_t::came()
{
  if (_changed)
    _changed();
}

void relief_store_t::raise(double low, double high) noexcept
{
  _heights.low = std::min(_heights.low, low);
  _heights.high = std::max(_heights.high, high);
}

void relief_store_t::release(ground_t &tile)
{
  _device.destroy(tile.vertices);
  _device.destroy(tile.points);
}

void relief_store_t::release(site_t &tile)
{
  _device.destroy(tile.vertices);
  _device.destroy(tile.indices);
}

void relief_store_t::trim(std::uint64_t frame)
{
  if (_bytes <= bytes_most)
    return;
  struct old_t
  {
    std::uint64_t used;
    tile_id_t id;
    bool site;
  };
  std::vector<old_t> old;
  _ground.each(
    [&](tile_id_t id, const ground_t &tile)
    {
      if (tile.used != frame)
        old.push_back({tile.used, id, false});
    });
  _sites.each(
    [&](tile_id_t id, const site_t &tile)
    {
      if (tile.used != frame && tile.ready)
        old.push_back({tile.used, id, true});
    });
  std::ranges::sort(old, {}, &old_t::used);
  for (const auto &[used, id, site] : old)
  {
    if (_bytes <= bytes_most)
      return;
    if (site)
    {
      auto &tile = *_sites.find(id);
      _bytes -= tile.bytes;
      release(tile);
      tile.vertices = tile.indices = {};
      tile.count = 0;
      tile.bytes = 0;
      tile.ready = false;
    }
    else
    {
      auto &tile = *_ground.find(id);
      _bytes -= tile.bytes;
      release(tile);
      _ground.erase(id);
    }
  }
}

relief_store_t::ground_t *relief_store_t::ground(tile_id_t tile) noexcept
{
  return _ground.find(tile);
}

relief_store_t::ground_t *relief_store_t::ground_round(tile_id_t tile, tile_id_t &found) noexcept
{
  const auto deepest = _ground.nearest(tile);
  if (!deepest)
    return nullptr;
  found = *deepest;
  return _ground.find(*deepest);
}

relief_store_t::site_t *relief_store_t::site(tile_id_t tile)
{
  auto *found = _sites.find(tile);
  if (found && !found->ready && !found->loading && !_stopped)
    load_site(tile);
  return found;
}

double relief_store_t::height(world_t world) noexcept
{
  const double x = world.x - std::floor(world.x);
  if (world.y < 0 || world.y >= 1)
    return 0;
  const double count = std::exp2(zoom_most);
  const tile_id_t deepest{zoom_most, std::uint32_t(x * count), std::uint32_t(world.y * count)};
  tile_id_t at;
  const auto *tile = reaches(deepest) ? ground_round(deepest, at) : nullptr;
  if (!tile)
    return 0;
  const double part = std::exp2(at.z);
  return tile->shape->at((x * part - at.x) * tile_units, (world.y * part - at.y) * tile_units);
}

const height_range_t &relief_store_t::heights() const noexcept
{
  return _heights;
}

const std::string &relief_store_t::failure() const noexcept
{
  return _failure;
}

std::uint64_t relief_store_t::bytes() const noexcept
{
  return _bytes;
}

void relief_store_t::stop() noexcept
{
  _stopped = true;
  _changed = nullptr;
}
} // namespace tessera
