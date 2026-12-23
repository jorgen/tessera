#include "convert/heights.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <coroutine>
#include <format>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <string_view>
#include <unordered_map>
#include <utility>

#include <vio/operation/sleep.h>
#include <vio/operation/work.h>
#include <vio/thread_pool.h>

#include "convert/coverage.h"
#include "convert/geotiff.h"
#include "convert/terrain_png.h"
#include "pmtiles.h"
#include "terrain.h"
#include "tessera/utm.h"

namespace tessera::convert
{
namespace
{
constexpr std::size_t side = terrain_side;
constexpr std::size_t pixels = side * side;
// Tiles are made in squares of so many zooms, each a task of its own.
constexpr int square_zooms = 4;
constexpr int downloads_most = 16;
constexpr std::size_t leaf_entries = 4096;

// The heights of a tile before the world's are mixed in, and how much they count: all of it everywhere if
// `weights` is empty.
struct layer_t
{
  std::vector<float> heights;
  std::vector<float> weights;
};
using layers_t = std::vector<std::pair<tile_id_t, layer_t>>;

// `work` for 0 to count - 1, so many of them at once.
vio::task_t<void> each(int at_once, std::size_t count, std::function<vio::task_t<void>(std::size_t)> work)
{
  struct state_t
  {
    std::function<vio::task_t<void>(std::size_t)> work;
    std::size_t next = 0;
    std::size_t count = 0;
    int running = 0;
    std::coroutine_handle<> waiting;
  };
  struct done_t
  {
    state_t &state;
    [[nodiscard]] bool await_ready() const noexcept
    {
      return state.running == 0;
    }
    void await_suspend(std::coroutine_handle<> handle) const noexcept
    {
      state.waiting = handle;
    }
    void await_resume() const noexcept
    {
    }
  };
  const auto state = std::make_shared<state_t>(state_t{.work = std::move(work), .count = count});
  const auto worker = [](std::shared_ptr<state_t> state) -> vio::detached_task_t
  {
    while (state->next < state->count)
      co_await state->work(state->next++);
    if (--state->running == 0 && state->waiting)
      state->waiting.resume();
  };
  const int workers = int(std::min(std::size_t(at_once), count));
  state->running = workers;
  for (int i = 0; i < workers; ++i)
    worker(state);
  co_await done_t{*state};
}

template <typename T>
vio::task_t<std::expected<T, std::string>> on_pool(vio::event_loop_t &loop, vio::thread_pool_t &pool, std::function<std::expected<T, std::string>()> make)
{
  std::vector<std::function<std::expected<T, vio::error_t>()>> work;
  work.emplace_back(
    [make = std::move(make)]() -> std::expected<T, vio::error_t>
    {
      auto made = make();
      if (!made)
        return std::unexpected(vio::error_t{.code = -1, .msg = made.error()});
      return std::move(*made);
    });
  auto made = co_await vio::schedule_work<T>(loop, pool, std::move(work));
  if (!made.front())
    co_return std::unexpected(made.front().error().msg);
  co_return std::move(*made.front());
}

struct placed_t
{
  packed_file_t file;
  utm_t low;
  utm_t high;
};

// The grids of late, unpacked. Those that ask for one that is being read wait for it.
class grids_t
{
public:
  explicit grids_t(std::size_t most)
    : _most(most)
  {
  }

  using grid_ptr_t = std::shared_ptr<const grid_t>;
  using answer_t = std::expected<grid_ptr_t, std::string>;

  answer_t get(const std::vector<placed_t> &files, std::size_t index)
  {
    std::promise<answer_t> promise;
    std::shared_future<answer_t> answer;
    bool mine = false;
    {
      const std::lock_guard lock(_mutex);
      auto &kept = _kept[index];
      if (!kept.answer.valid())
      {
        kept.answer = promise.get_future().share();
        mine = true;
      }
      kept.used = ++_clock;
      answer = kept.answer;
      while (_kept.size() > _most)
        _kept.erase(std::ranges::min_element(_kept, {}, [](const auto &one) { return one.second.used; }));
    }
    if (mine)
    {
      const auto read = [&]() -> answer_t
      {
        const auto bytes = read_file(files[index].file);
        if (!bytes)
          return std::unexpected(bytes.error());
        auto grid = read_geotiff(*bytes);
        if (!grid)
          return std::unexpected(std::format("{}: {}", files[index].file.name, grid.error()));
        return std::make_shared<const grid_t>(std::move(*grid));
      };
      promise.set_value(read());
    }
    return answer.get();
  }

private:
  struct kept_t
  {
    std::shared_future<answer_t> answer;
    std::uint64_t used = 0;
  };
  std::size_t _most;
  std::mutex _mutex;
  std::map<std::size_t, kept_t> _kept;
  std::uint64_t _clock = 0;
};

// Between four heights of one grid, if it has them all.
std::optional<float> height_at(const grid_t &grid, utm_t place)
{
  const double x = (place.east - grid.east) / grid.step;
  const double y = (grid.north - place.north) / grid.step;
  if (!(x >= 0 && y >= 0 && x <= grid.width - 1 && y <= grid.height - 1))
    return std::nullopt;
  const int x0 = std::min(int(x), grid.width - 2);
  const int y0 = std::min(int(y), grid.height - 2);
  const auto px = float(x - x0);
  const auto py = float(y - y0);
  const auto *at = &grid.heights[std::size_t(y0) * std::size_t(grid.width) + std::size_t(x0)];
  const auto *below = at + grid.width;
  if (at[0] == grid_t::none || at[1] == grid_t::none || below[0] == grid_t::none || below[1] == grid_t::none)
    return std::nullopt;
  return (at[0] * (1 - px) + at[1] * px) * (1 - py) + (below[0] * (1 - px) + below[1] * px) * py;
}

// Where grids meet, or one has a hole: each of the four from the first that has it.
std::optional<float> height_at(const std::vector<grids_t::grid_ptr_t> &grids, utm_t place)
{
  if (grids.empty())
    return std::nullopt;
  const auto &first = *grids.front();
  const double x = (place.east - first.east) / first.step;
  const double y = (first.north - place.north) / first.step;
  const double x0 = std::floor(x);
  const double y0 = std::floor(y);
  double sum = 0;
  double count = 0;
  for (int i = 0; i < 4; ++i)
  {
    const utm_t corner{first.east + (x0 + (i & 1)) * first.step, first.north - (y0 + (i >> 1)) * first.step};
    for (const auto &grid : grids)
    {
      const auto column = std::lround((corner.east - grid->east) / grid->step);
      const auto row = std::lround((grid->north - corner.north) / grid->step);
      if (column < 0 || row < 0 || column >= grid->width || row >= grid->height)
        continue;
      const float height = grid->heights[std::size_t(row) * std::size_t(grid->width) + std::size_t(column)];
      if (height == grid_t::none)
        continue;
      const double weight = ((i & 1) != 0 ? x - x0 : 1 - (x - x0)) * ((i >> 1) != 0 ? y - y0 : 1 - (y - y0));
      sum += height * weight;
      count += weight;
      break;
    }
  }
  return count > 0 ? std::optional(float(sum / count)) : std::nullopt;
}

// A tile of the deepest zoom out of the grids; nothing where they have no part in it.
std::expected<std::optional<layer_t>, std::string> sample(tile_id_t tile, const std::vector<placed_t> &files, const coverage_t &coverage, int zone, grids_t &grids)
{
  // Exact at every eighth pixel, and straight between: over so little that is right to a millimetre.
  constexpr std::size_t knots = 33;
  constexpr double apart = double(side) / (knots - 1);
  std::vector<utm_t> places(knots * knots);
  std::vector<double> weights(knots * knots);
  utm_t low{1e300, 1e300};
  utm_t high{-1e300, -1e300};
  double least = 1;
  double most = 0;
  for (std::size_t i = 0; i < places.size(); ++i)
  {
    const double count = std::exp2(-tile.z);
    const auto place = places[i] = to_utm(to_lat_lon({(tile.x + double(i % knots) / (knots - 1)) * count, (tile.y + double(i / knots) / (knots - 1)) * count}), zone);
    weights[i] = coverage.weight(place);
    least = std::min(least, weights[i]);
    most = std::max(most, weights[i]);
    low = {std::min(low.east, place.east), std::min(low.north, place.north)};
    high = {std::max(high.east, place.east), std::max(high.north, place.north)};
  }
  if (most <= 0)
    return std::nullopt;
  std::vector<grids_t::grid_ptr_t> around;
  for (std::size_t i = 0; i < files.size(); ++i)
  {
    if (files[i].low.east > high.east || files[i].high.east < low.east || files[i].low.north > high.north || files[i].high.north < low.north)
      continue;
    auto grid = grids.get(files, i);
    if (!grid)
      return std::unexpected(grid.error());
    around.push_back(std::move(*grid));
  }
  layer_t out;
  out.heights.resize(pixels);
  if (least < 1)
    out.weights.resize(pixels, 1);
  std::size_t first = 0;
  for (std::size_t y = 0; y < side; ++y)
  {
    const double v = (double(y) + 0.5) / apart;
    const auto row = std::size_t(v);
    const double py = v - double(row);
    for (std::size_t x = 0; x < side; ++x)
    {
      const double u = (double(x) + 0.5) / apart;
      const auto column = std::size_t(u);
      const double px = u - double(column);
      const auto between = [&](auto &&value)
      {
        const auto at = row * knots + column;
        return (value(at) * (1 - px) + value(at + 1) * px) * (1 - py) + (value(at + knots) * (1 - px) + value(at + knots + 1) * px) * py;
      };
      const utm_t place{between([&](std::size_t i) { return places[i].east; }), between([&](std::size_t i) { return places[i].north; })};
      std::optional<float> height;
      // The one that had the last is likely to have this.
      for (std::size_t i = 0; i < around.size() && !height; ++i)
      {
        const auto which = (first + i) % around.size();
        height = height_at(*around[which], place);
        if (height)
          first = which;
      }
      if (!height)
        height = height_at(around, place);
      const auto at = y * side + x;
      double weight = least < 1 ? coverage.weight(place) : 1;
      if (!height)
      {
        weight = 0;
        if (out.weights.empty())
          out.weights.resize(pixels, 1);
      }
      out.heights[at] = height.value_or(0.0f);
      if (!out.weights.empty())
        out.weights[at] = float(weight);
    }
  }
  return out;
}

// The tiles one zoom further out than all of these.
layers_t further_out(const layers_t &from)
{
  std::unordered_map<tile_id_t, std::array<const layer_t *, 4>> parents;
  for (const auto &[id, layer] : from)
    parents[id.ancestor()][std::size_t(id.quadrant_at(id.z - 1))] = &layer;
  layers_t out;
  for (const auto &[id, children] : parents)
  {
    layer_t layer{.heights = std::vector<float>(pixels), .weights = std::vector<float>(pixels)};
    bool whole = true;
    for (std::size_t i = 0; i < 4; ++i)
    {
      const auto *child = children[i];
      if (!child)
      {
        whole = false;
        continue;
      }
      for (std::size_t y = 0; y < side; y += 2)
      {
        for (std::size_t x = 0; x < side; x += 2)
        {
          float sum = 0;
          float count = 0;
          for (const auto at : {y * side + x, y * side + x + 1, (y + 1) * side + x, (y + 1) * side + x + 1})
          {
            const float weight = child->weights.empty() ? 1.0f : child->weights[at];
            sum += child->heights[at] * weight;
            count += weight;
          }
          const auto to = (y / 2 + (i >> 1) * side / 2) * side + x / 2 + (i & 1) * side / 2;
          layer.heights[to] = count > 0 ? sum / count : 0;
          layer.weights[to] = count / 4;
        }
      }
      whole = whole && child->weights.empty();
    }
    if (whole)
      layer.weights.clear();
    out.emplace_back(id, std::move(layer));
  }
  return out;
}

struct square_t
{
  layers_t layers;
  layers_t top; // those of the least zoom among them, for what is further out
};

std::string json_text(std::string_view text)
{
  std::string out = "\"";
  for (const char c : text)
  {
    if (c == '"' || c == '\\')
      out += '\\';
    if (static_cast<unsigned char>(c) >= 0x20)
      out += c;
  }
  return out + '"';
}

class conversion_t
{
public:
  conversion_t(vio::event_loop_t &loop, heights_config_t config)
    : _loop(loop)
    , _config(std::move(config))
    , _pool(std::max(_config.jobs, 1))
    , _grids(std::size_t(std::max(_config.jobs, 1)) * 2 + 4)
  {
  }

  vio::task_t<std::expected<heights_report_t, std::string>> run()
  {
    const int parts = _config.parts;
    if (_config.files.empty() || !_config.world || parts < 1 || parts > 256 || (parts & (parts - 1)) != 0)
      co_return std::unexpected("nothing to do, or not as it can be done: no files, no world, or a part of a metre that is not 1, 2, 4 and so on to 256");
    if (std::filesystem::exists(_config.to))
      co_return std::unexpected(std::format("{} is there already", _config.to.string()));
    co_await look();
    if (_why.empty())
    {
      auto part = _config.to;
      part += ".part";
      _out.open(part, std::ios::binary | std::ios::trunc);
      if (!_out)
        co_return std::unexpected(std::format("{} cannot be written", part.string()));
      write(std::vector<std::byte>(pmtiles::start_bytes));
      co_await make();
      if (_why.empty())
        finish();
      _out.close();
      std::error_code failed;
      if (_why.empty() && !_out)
        _why = std::format("{} could not be written to its end", part.string());
      if (_why.empty())
        std::filesystem::rename(part, _config.to, failed);
      else
        std::filesystem::remove(part, failed);
      if (_why.empty() && failed)
        _why = failed.message();
    }
    if (!_why.empty())
      co_return std::unexpected(_why);
    co_return _report;
  }

private:
  void say(const std::string &what)
  {
    if (_config.say)
      _config.say(what);
  }
  void fail(std::string why)
  {
    if (_why.empty())
      _why = std::move(why);
  }

  // Where the heights are.
  vio::task_t<void> look()
  {
    struct seen_t
    {
      placed_t file;
      cells_t cells;
      int zone = 0;
      double step = 0;
      bool wanted = false;
    };
    std::vector<seen_t> seen(_config.files.size());
    std::size_t done = 0;
    co_await each(_config.jobs, seen.size(),
                  [&](std::size_t i) -> vio::task_t<void>
                  {
                    if (!_why.empty())
                      co_return;
                    auto one = co_await on_pool<std::shared_ptr<seen_t>>(_loop, _pool,
                                                                       [&file = _config.files[i], within = _config.within]() -> std::expected<std::shared_ptr<seen_t>, std::string>
                                                                       {
                                                                         const auto bytes = read_file(file);
                                                                         if (!bytes)
                                                                           return std::unexpected(bytes.error());
                                                                         auto grid = read_geotiff(*bytes, false);
                                                                         auto out = std::make_shared<seen_t>();
                                                                         if (grid)
                                                                         {
                                                                           out->zone = grid->zone;
                                                                           out->step = grid->step;
                                                                           out->file = {file, {grid->east, grid->north - (grid->height - 1) * grid->step}, {grid->east + (grid->width - 1) * grid->step, grid->north}};
                                                                           if (within && !touches(out->file, grid->zone, *within))
                                                                             return out;
                                                                           grid = read_geotiff(*bytes);
                                                                         }
                                                                         if (!grid)
                                                                           return std::unexpected(std::format("{}: {}", file.name, grid.error()));
                                                                         if (grid->width < 2 || grid->height < 2)
                                                                           return std::unexpected(std::format("{}: too small", file.name));
                                                                         out->cells = cells_of(*grid);
                                                                         if (within)
                                                                           cut(out->cells, grid->zone, *within);
                                                                         out->wanted = std::ranges::any_of(out->cells.known, [](auto count) { return count > 0; });
                                                                         return out;
                                                                       });
                    if (!one)
                      co_return fail(one.error());
                    seen[i] = std::move(**one);
                    if (++done % 25 == 0 || done == seen.size())
                      say(std::format("looked at {} of {} files", done, seen.size()));
                  });
    if (!_why.empty())
      co_return;
    std::vector<cells_t> cells;
    for (auto &one : seen)
    {
      if (!one.wanted)
        continue;
      if (_files.empty())
      {
        _zone = one.zone;
        _step = one.step;
      }
      if (one.zone != _zone || one.step != _step)
        co_return fail(std::format("{} is in another zone than the first, or finer or coarser", one.file.file.name));
      _files.push_back(std::move(one.file));
      cells.push_back(std::move(one.cells));
    }
    if (_files.empty())
      co_return fail("there are no heights there");
    _report.files = _files.size();
    _coverage = std::make_unique<coverage_t>(cells, _config.over);
  }

  static bool inside(utm_t place, int zone, const std::pair<lat_lon_t, lat_lon_t> &within)
  {
    const auto at = from_utm(place, zone);
    return at.lat >= within.first.lat && at.lat <= within.second.lat && at.lon >= within.first.lon && at.lon <= within.second.lon;
  }

  // Whether the box that holds the corners, with some to spare for how it bends, meets the file.
  static bool touches(const placed_t &file, int zone, const std::pair<lat_lon_t, lat_lon_t> &within)
  {
    utm_t low{1e300, 1e300};
    utm_t high{-1e300, -1e300};
    for (int i = 0; i < 25; ++i)
    {
      const auto at = to_utm({std::lerp(within.first.lat, within.second.lat, i % 5 / 4.0), std::lerp(within.first.lon, within.second.lon, i / 5 / 4.0)}, zone);
      low = {std::min(low.east, at.east), std::min(low.north, at.north)};
      high = {std::max(high.east, at.east), std::max(high.north, at.north)};
    }
    const double spare = 0.05 * std::max(high.east - low.east, high.north - low.north);
    return file.low.east <= high.east + spare && file.high.east >= low.east - spare && file.low.north <= high.north + spare && file.high.north >= low.north - spare;
  }

  static void cut(cells_t &cells, int zone, const std::pair<lat_lon_t, lat_lon_t> &within)
  {
    for (int y = 0; y < cells.high; ++y)
    {
      for (int x = 0; x < cells.wide; ++x)
      {
        if (!inside({(double(cells.left + x) + 0.5) * cells.side, (double(cells.bottom + y) + 0.5) * cells.side}, zone, within))
          cells.known[std::size_t(y) * std::size_t(cells.wide) + std::size_t(x)] = 0;
      }
    }
  }

  vio::task_t<void> make()
  {
    // The box, by places along its sides: they are not straight in the tiles.
    const auto box = _coverage->box();
    world_t low{1, 1};
    world_t high{0, 0};
    constexpr int along = 64;
    for (int i = 0; i <= along; ++i)
    {
      const double t = double(i) / along;
      const double east = std::lerp(box.low.east, box.high.east, t);
      const double north = std::lerp(box.low.north, box.high.north, t);
      for (const auto &place : {utm_t{east, box.low.north}, utm_t{east, box.high.north}, utm_t{box.low.east, north}, utm_t{box.high.east, north}})
      {
        const auto world = to_world(from_utm(place, _zone));
        low = {std::min(low.x, world.x), std::min(low.y, world.y)};
        high = {std::max(high.x, world.x), std::max(high.y, world.y)};
      }
    }
    _low = to_lat_lon({low.x, high.y});
    _high = to_lat_lon({high.x, low.y});
    const double middle = (_low.lat + _high.lat) / 2 * std::numbers::pi / 180;
    const int fits = int(std::ceil(std::log2(40075016.686 * std::cos(middle) / double(side) / _step) - 0.1));
    const int deepest = std::clamp(_config.zoom_most >= 0 ? _config.zoom_most : fits, 0, std::min(_config.world->zoom_most(), 20));
    const int least = std::clamp(_config.zoom_least, 0, deepest);
    _report.zoom_most = deepest;
    const int square_zoom = std::max(deepest - square_zooms, least);
    std::vector<tile_id_t> squares;
    const double count = std::exp2(square_zoom);
    for (auto y = std::uint32_t(low.y * count); y <= std::uint32_t(std::min(high.y * count, count - 1)); ++y)
    {
      for (auto x = std::uint32_t(low.x * count); x <= std::uint32_t(std::min(high.x * count, count - 1)); ++x)
        squares.push_back({std::uint8_t(square_zoom), x, y});
    }
    // So that each is by the last, and the grids it needs are likely to be there.
    std::ranges::sort(squares, {}, pmtiles::number_of);
    say(std::format("{} files have heights; tiles to zoom {}, in {} squares", _files.size(), deepest, squares.size()));

    layers_t tops;
    std::size_t done = 0;
    co_await each(_config.jobs, squares.size(),
                  [&](std::size_t i) -> vio::task_t<void>
                  {
                    if (!_why.empty())
                      co_return;
                    auto made = co_await on_pool<std::shared_ptr<square_t>>(_loop, _pool, [this, square = squares[i], deepest] { return square_of(square, deepest); });
                    if (!made)
                      co_return fail(made.error());
                    for (auto &top : (*made)->top)
                      tops.push_back(std::move(top));
                    co_await put(std::move((*made)->layers));
                    if (++done % 50 == 0 || done == squares.size())
                      say(std::format("{} of {} squares, {} tiles, {:.2f} GB", done, squares.size(), _entries.size(), double(_at) / 1e9));
                  });
    for (int z = square_zoom - 1; z >= least && _why.empty(); --z)
    {
      tops = further_out(tops);
      co_await put(tops);
    }
  }

  std::expected<std::shared_ptr<square_t>, std::string> square_of(tile_id_t square, int deepest)
  {
    auto out = std::make_shared<square_t>();
    layers_t layers;
    const int zooms = deepest - square.z;
    for (std::uint32_t y = 0; y < 1u << zooms; ++y)
    {
      for (std::uint32_t x = 0; x < 1u << zooms; ++x)
      {
        const tile_id_t tile{std::uint8_t(deepest), (square.x << zooms) + x, (square.y << zooms) + y};
        auto layer = sample(tile, _files, *_coverage, _zone, _grids);
        if (!layer)
          return std::unexpected(layer.error());
        if (*layer)
          layers.emplace_back(tile, std::move(**layer));
      }
    }
    for (int z = deepest; z > square.z; --z)
    {
      auto next = further_out(layers);
      std::ranges::move(layers, std::back_inserter(out->layers));
      layers = std::move(next);
    }
    out->top = layers;
    std::ranges::move(layers, std::back_inserter(out->layers));
    return out;
  }

  // Mixes the world's in where it is needed, and writes them.
  vio::task_t<void> put(layers_t layers)
  {
    const auto all = std::make_shared<layers_t>(std::move(layers));
    const auto world = std::make_shared<std::vector<std::vector<std::byte>>>(all->size());
    std::vector<std::size_t> mixed;
    for (std::size_t i = 0; i < all->size(); ++i)
    {
      if (!(*all)[i].second.weights.empty())
        mixed.push_back(i);
    }
    _report.mixed += mixed.size();
    co_await each(std::max(downloads_most / std::max(_config.jobs, 1), 2), mixed.size(),
                  [&](std::size_t i) -> vio::task_t<void>
                  {
                    const auto id = (*all)[mixed[i]].first;
                    for (int tries = 0; _why.empty(); ++tries)
                    {
                      auto got = co_await _config.world->fetch(id, nullptr);
                      if (got)
                      {
                        (*world)[mixed[i]] = std::move(*got);
                        co_return;
                      }
                      if (tries == 5)
                        co_return fail(std::format("the world's {}/{}/{}: {}", id.z, id.x, id.y, got.error().msg));
                      (void)co_await vio::sleep(_loop, std::chrono::seconds(1 << tries));
                    }
                  });
    if (!_why.empty())
      co_return;
    using pictures_t = std::shared_ptr<std::vector<std::vector<std::byte>>>;
    const auto made = co_await on_pool<pictures_t>(_loop, _pool,
                                                   [all, world, parts = _config.parts, deepest = _report.zoom_most]() -> std::expected<pictures_t, std::string>
                                                   {
                                                     auto out = std::make_shared<std::vector<std::vector<std::byte>>>();
                                                     for (std::size_t i = 0; i < all->size(); ++i)
                                                     {
                                                       auto &[id, layer] = (*all)[i];
                                                       if (!layer.weights.empty())
                                                       {
                                                         std::vector<float> under(pixels);
                                                         if (!(*world)[i].empty())
                                                         {
                                                           auto read = read_terrain((*world)[i]);
                                                           if (!read)
                                                             return std::unexpected(std::format("the world's {}/{}/{}: {}", id.z, id.x, id.y, read.error()));
                                                           under = std::move(*read);
                                                         }
                                                         for (std::size_t p = 0; p < pixels; ++p)
                                                           layer.heights[p] = std::lerp(under[p], layer.heights[p], layer.weights[p]);
                                                       }
                                                       // A step up is as steep at every zoom, so further out they may be higher.
                                                       out->push_back(write_terrain(layer.heights, std::max(parts >> (deepest - id.z), 1)));
                                                     }
                                                     return out;
                                                   });
    if (!made)
      co_return fail(made.error());
    for (std::size_t i = 0; i < all->size(); ++i)
    {
      const auto &bytes = (**made)[i];
      const auto offset = place_of(bytes);
      _entries.push_back({.first = pmtiles::number_of((*all)[i].first), .offset = offset, .size = std::uint32_t(bytes.size())});
    }
  }

  // Where a picture is in the file. The sea is the same everywhere, and small.
  std::uint64_t place_of(const std::vector<std::byte> &bytes)
  {
    std::string key;
    if (bytes.size() < 1024)
    {
      key.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
      if (const auto found = _same.find(key); found != _same.end())
        return found->second;
    }
    const auto offset = _at - pmtiles::start_bytes;
    write(bytes);
    ++_report.contents;
    if (!key.empty())
      _same.emplace(std::move(key), offset);
    return offset;
  }

  void write(const std::vector<std::byte> &bytes)
  {
    _out.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    _at += bytes.size();
    if (!_out)
      fail("the file cannot be written: is the disk full?");
  }

  void finish()
  {
    std::ranges::sort(_entries, {}, &pmtiles::entry_t::first);
    std::vector<pmtiles::entry_t> entries;
    for (const auto &entry : _entries)
    {
      if (!entries.empty() && entries.back().offset == entry.offset && entries.back().first + entries.back().run == entry.first)
        ++entries.back().run;
      else
        entries.push_back(entry);
    }
    const auto text = std::format(R"({{"name":"heights","description":"Heights of the ground, metres: red * 256 + green + blue / 256 - 32768","attribution":{},"encoding":"terrarium","type":"baselayer"}})", json_text(_config.credit));
    pmtiles::header_t header{.zoom_least = std::uint8_t(std::clamp(_config.zoom_least, 0, _report.zoom_most)), .zoom_most = std::uint8_t(_report.zoom_most), .low = _low, .high = _high};
    header.tiles = {pmtiles::start_bytes, _at - pmtiles::start_bytes};
    header.leaves = {_at, 0};
    header.addressed = _entries.size();
    header.entries = entries.size();
    header.contents = _report.contents;
    const std::size_t room = pmtiles::start_bytes - pmtiles::header_bytes;
    auto root = pmtiles::write_directory(entries);
    if (root.size() + text.size() > room)
    {
      std::vector<pmtiles::entry_t> leaves;
      for (std::size_t i = 0; i < entries.size(); i += leaf_entries)
      {
        const auto leaf = pmtiles::write_directory(std::span(entries).subspan(i, std::min(leaf_entries, entries.size() - i)));
        leaves.push_back({.first = entries[i].first, .offset = header.leaves.size, .size = std::uint32_t(leaf.size()), .run = 0});
        header.leaves.size += leaf.size();
        write(leaf);
      }
      root = pmtiles::write_directory(leaves);
    }
    if (root.size() + text.size() > room)
      return fail("too many tiles, or too long a credit, for one file");
    header.root = {pmtiles::header_bytes, root.size()};
    header.metadata = {pmtiles::header_bytes + root.size(), text.size()};
    _report.tiles = _entries.size();
    _report.bytes = _at;
    _out.seekp(0);
    write(pmtiles::write_header(header));
    write(root);
    _out.write(text.data(), std::streamsize(text.size()));
  }

  vio::event_loop_t &_loop;
  heights_config_t _config;
  heights_report_t _report;
  std::string _why;
  std::vector<placed_t> _files;
  int _zone = 0;
  double _step = 1;
  std::unique_ptr<coverage_t> _coverage;
  lat_lon_t _low;
  lat_lon_t _high;
  std::ofstream _out;
  std::uint64_t _at = 0;
  std::vector<pmtiles::entry_t> _entries;
  std::unordered_map<std::string, std::uint64_t> _same;
  vio::thread_pool_t _pool;
  grids_t _grids;
};
} // namespace

vio::task_t<std::expected<heights_report_t, std::string>> convert_heights(vio::event_loop_t &loop, heights_config_t config)
{
  conversion_t conversion(loop, std::move(config));
  co_return co_await conversion.run();
}
} // namespace tessera::convert
