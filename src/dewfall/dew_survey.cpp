#include "tessera/dew_survey.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <coroutine>
#include <cstring>
#include <format>
#include <functional>
#include <numbers>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <dew/access/query.h>

#include <vio/operation/work.h>

namespace tessera
{
namespace
{
constexpr double pi = std::numbers::pi;

// Krüger's series for the transverse Mercator projection, on the GRS80 ellipsoid: to a millimetre
// inside a zone.
struct series_t
{
  static constexpr double n = 1 / (2 * 298.257222101 - 1);
  static constexpr double radius = 6378137.0 / (1 + n) * (1 + n * n / 4 + n * n * n * n / 64) * 0.9996;
  static constexpr double forth[] = {n / 2 - 2 * n * n / 3 + 5 * n * n * n / 16, 13 * n *n / 48 - 3 * n * n * n / 5, 61 * n * n * n / 240};
  static constexpr double back[] = {n / 2 - 2 * n * n / 3 + 37 * n * n * n / 96, n *n / 48 + n * n * n / 15, 17 * n * n * n / 480};
  static constexpr double latitude[] = {2 * n - 2 * n * n / 3 - 2 * n * n * n, 7 * n *n / 3 - 8 * n * n * n / 5, 56 * n * n * n / 15};
};

double middle_of(int zone)
{
  return (zone * 6 - 183) * pi / 180;
}

std::string take_error(dew_error_t *error)
{
  if (!error)
    return "dewfall gives no reason";
  int code = 0;
  const char *text = nullptr;
  std::size_t size = 0;
  dew_error_get_info(error, &code, &text, &size);
  std::string out(text ? std::string_view(text, size) : std::string_view());
  dew_error_destroy(error);
  return out;
}
} // namespace

utm_t to_utm(lat_lon_t place, int zone) noexcept
{
  const double lat = place.lat * pi / 180;
  const double lon = place.lon * pi / 180 - middle_of(zone);
  const double c = 2 * std::sqrt(series_t::n) / (1 + series_t::n);
  const double t = std::sinh(std::atanh(std::sin(lat)) - c * std::atanh(c * std::sin(lat)));
  const double x = std::atan2(t, std::cos(lon));
  const double y = std::asinh(std::sin(lon) / std::sqrt(t * t + std::cos(lon) * std::cos(lon)));
  double east = y;
  double north = x;
  for (int i = 0; i < 3; ++i)
  {
    const double times = 2 * (i + 1);
    east += series_t::forth[i] * std::cos(times * x) * std::sinh(times * y);
    north += series_t::forth[i] * std::sin(times * x) * std::cosh(times * y);
  }
  return {500000 + series_t::radius * east, series_t::radius * north};
}

lat_lon_t from_utm(utm_t place, int zone) noexcept
{
  const double x = place.north / series_t::radius;
  const double y = (place.east - 500000) / series_t::radius;
  double turned = x;
  double across = y;
  for (int i = 0; i < 3; ++i)
  {
    const double times = 2 * (i + 1);
    turned -= series_t::back[i] * std::sin(times * x) * std::cosh(times * y);
    across -= series_t::back[i] * std::cos(times * x) * std::sinh(times * y);
  }
  const double c = std::asin(std::sin(turned) / std::cosh(across));
  double lat = c;
  for (int i = 0; i < 3; ++i)
    lat += series_t::latitude[i] * std::sin(2 * (i + 1) * c);
  return {lat * 180 / pi, (middle_of(zone) + std::atan2(std::sinh(across), std::cos(turned))) * 180 / pi};
}

namespace
{
// A tile's units as a function of metres east and north: exact at nine places of the box that is asked
// for, and between them as a parabola goes. Over a tile of some kilometres that is right to a
// centimetre, and it is some multiplications where the projections are many sines.
struct mapping_t
{
  utm_t low, size;
  std::array<std::array<double, 2>, 9> at{};

  mapping_t(tile_id_t tile, utm_t from, utm_t to, int zone)
    : low(from)
    , size{to.east - from.east, to.north - from.north}
  {
    for (std::size_t i = 0; i < 9; ++i)
    {
      const auto world = to_world(from_utm({low.east + size.east * 0.5 * double(i % 3), low.north + size.north * 0.5 * double(i / 3)}, zone));
      const double count = std::exp2(tile.z);
      at[i] = {(world.x * count - tile.x) * tile_units, (world.y * count - tile.y) * tile_units};
    }
  }
  [[nodiscard]] std::array<float, 2> operator()(double east, double north) const
  {
    const auto weights = [](double t) { return std::array{(1 - t) * (1 - 2 * t), 4 * t * (1 - t), t * (2 * t - 1)}; };
    const auto across = weights((east - low.east) / size.east);
    const auto along = weights((north - low.north) / size.north);
    double x = 0;
    double y = 0;
    for (std::size_t i = 0; i < 9; ++i)
    {
      const double weight = across[i % 3] * along[i / 3];
      x += at[i][0] * weight;
      y += at[i][1] * weight;
    }
    return {float(x), float(y)};
  }
};

// The classes of the LAS format. What is noise is not a point at all.
std::optional<sample_kind_t> kind_of(std::uint8_t cls)
{
  switch (cls)
  {
  case 2:  // ground
  case 8:  // a point that stands for the ground round it
  case 9:  // water
  case 11: // road
    return sample_kind_t::ground;
  case 3:
  case 4:
  case 5:
    return sample_kind_t::plant;
  case 6:
    return sample_kind_t::building;
  case 7:
  case 18:
    return std::nullopt;
  default:
    return sample_kind_t::other;
  }
}

class dew_survey_t final : public survey_t
{
public:
  dew_survey_t(vio::event_loop_t &loop, vio::thread_pool_t &pool, dew_survey_config_t config)
    : _loop(loop)
    , _pool(pool)
    , _config(std::move(config))
    , _link(std::make_shared<link_t>(link_t{this}))
    , _pump(dew_pump_create())
  {
    // From any thread: it only has the loop come here.
    struct wake_t
    {
      static void call(void *user)
      {
        auto &self = *static_cast<dew_survey_t *>(user);
        self._loop.run_in_loop(
          [link = self._link]
          {
            if (link->survey)
              link->survey->poll();
          });
      }
    };
    dew_pump_set_wake_callback(_pump, &wake_t::call, this);
  }

  ~dew_survey_t() override
  {
    _link->survey = nullptr;
    if (_dataset)
      dew_dataset_close(_dataset);
    dew_pump_set_wake_callback(_pump, nullptr, nullptr);
    dew_pump_destroy(_pump);
  }

  vio::task_t<std::expected<void, std::string>> open()
  {
    dew_error_t *error = nullptr;
    _dataset = dew_dataset_create(_config.url.data(), std::uint32_t(_config.url.size()), nullptr, 0, nullptr, _pump, &error);
    if (!_dataset)
      co_return std::unexpected(take_error(error));
    co_await until([this] { return dew_dataset_state(_dataset) != dew_dataset_opening; });
    if (dew_dataset_state(_dataset) == dew_dataset_error)
    {
      dew_dataset_get_error(_dataset, &error);
      co_return std::unexpected(take_error(error));
    }
    dew_dataset_get_info(_dataset, &_info);
    for (std::uint32_t i = 0; i < dew_dataset_attribute_count(_dataset); ++i)
    {
      char name[64]{};
      dew_dataset_get_attribute_name(_dataset, i, name, sizeof(name));
      _classes = _classes || std::string_view(name) == "classification";
      _shades = _shades || std::string_view(name) == "intensity";
    }
    if (!_classes)
      co_return std::unexpected("the points are not told apart: there is no classification");

    // How far the points reach, and how close they are at a level: the file says neither. So a level
    // that has enough of them, from the top down.
    const utm_t low{_info.aabb_min[0], _info.aabb_min[1]};
    const utm_t high{_info.aabb_max[0], _info.aabb_max[1]};
    for (int level = _info.root_lod;; --level)
    {
      auto request = co_await ask(low, high, level);
      if (!request)
        co_return std::unexpected(request.error());
      dew_request_result_t result{};
      dew_request_get_result(request->get(), &result);
      if (result.point_count == 0 && level <= _info.deepest_lod)
        co_return std::unexpected("there are no points");
      if (result.point_count < 20'000 && level > _info.deepest_lod)
        continue;
      learn(result, level);
      break;
    }
    co_return {};
  }

  [[nodiscard]] bounds_t bounds() const noexcept override
  {
    return _bounds;
  }

  vio::task_t<std::expected<std::vector<sample_t>, vio::error_t>> sample(tile_id_t tile, double margin, std::size_t most, vio::cancellation_t *) override
  {
    // The box round the tile, by its corners and the middles of its sides: those are not straight here.
    utm_t low{1e300, 1e300};
    utm_t high{-1e300, -1e300};
    const double size = std::exp2(-tile.z);
    for (int i = 0; i < 9; ++i)
    {
      const auto along = [&](int step) { return (-margin + step * 0.5 * (tile_units + 2 * margin)) / tile_units; };
      const auto place = to_utm(to_lat_lon({(tile.x + along(i % 3)) * size, (tile.y + along(i / 3)) * size}), _config.utm_zone);
      low = {std::min(low.east, place.east), std::min(low.north, place.north)};
      high = {std::max(high.east, place.east), std::max(high.north, place.north)};
    }
    // The deepest level that has no more than was asked for, by how close its points are.
    const utm_t inside_low{std::max(low.east, _low.east), std::max(low.north, _low.north)};
    const utm_t inside_high{std::min(high.east, _high.east), std::min(high.north, _high.north)};
    std::vector<sample_t> none;
    if (inside_low.east >= inside_high.east || inside_low.north >= inside_high.north)
      co_return none;
    const double area = (inside_high.east - inside_low.east) * (inside_high.north - inside_low.north);
    const double apart = std::sqrt(area / double(std::max<std::size_t>(most, 1)));
    const int level = std::clamp(int(std::floor(std::log2(apart / _spacing))) + _level, std::int32_t(0), _info.root_lod);

    struct part_t
    {
      request_t request;
      dew_request_result_t result{};
      std::size_t step = 1; // of so many points one is taken
    };
    std::vector<part_t> parts;
    const auto fetch = [&](utm_t from, utm_t to, int at, std::size_t step) -> vio::task_t<std::expected<bool, vio::error_t>>
    {
      auto got = co_await ask(from, to, at);
      if (!got)
        co_return std::unexpected(vio::error_t{.code = -1, .msg = got.error()});
      part_t part{.request = std::move(*got), .step = step};
      dew_request_get_result(part.request.get(), &part.result);
      if (part.result.point_count == 0)
        co_return false;
      parts.push_back(std::move(part));
      co_return true;
    };
    if (auto got = co_await fetch(low, high, level, 1); !got)
      co_return std::unexpected(got.error());
    // A level may have more than its spacing says, where a town is of many walls.
    if (!parts.empty())
      parts.front().step = std::max<std::size_t>(1, (parts.front().result.point_count + most) / (2 * std::max<std::size_t>(most, 1)));

    // A branch of dewfall's tree may have no coarser copy of itself, and then a coarse level has a hole
    // there and says nothing of it. So where a part of the tile has nothing, a finer level is asked,
    // for that part. Where there is nothing at all, as on water, that costs little.
    constexpr int cells = 8;
    const utm_t cell{(inside_high.east - inside_low.east) / cells, (inside_high.north - inside_low.north) / cells};
    std::array<bool, cells * cells> here{};
    for (const auto &part : parts)
    {
      for (std::size_t i = 0; i < part.result.point_count; ++i)
      {
        const auto p = value_at<std::array<double, 3>>(part.result.buffers[0].data, i);
        const int x = std::clamp(int((p[0] - inside_low.east) / cell.east), 0, cells - 1);
        const int y = std::clamp(int((p[1] - inside_low.north) / cell.north), 0, cells - 1);
        here[std::size_t(y * cells + x)] = true;
      }
    }
    for (int y = 0; y < cells; ++y)
    {
      for (int x = 0; x < cells; ++x)
      {
        const int start = x;
        while (x < cells && !here[std::size_t(y * cells + x)])
          ++x;
        if (x == start)
          continue;
        const utm_t from{inside_low.east + start * cell.east, inside_low.north + y * cell.north};
        const utm_t to{inside_low.east + x * cell.east, inside_low.north + (y + 1) * cell.north};
        for (int finer = 1; finer <= 3 && level - finer >= 0; ++finer)
        {
          auto got = co_await fetch(from, to, level - finer, std::size_t(1) << (2 * finer - 1));
          if (!got)
            co_return std::unexpected(got.error());
          if (*got)
            break;
        }
      }
    }
    const mapping_t mapping(tile, low, high, _config.utm_zone);
    // The buffers are the request's, and nobody touches it while this reads them.
    std::vector<std::function<std::expected<std::vector<sample_t>, vio::error_t>()>> work;
    work.emplace_back(
      [&]() -> std::expected<std::vector<sample_t>, vio::error_t>
      {
        std::vector<sample_t> out;
        for (const auto &part : parts)
          convert(part.result, part.step, mapping, margin, out);
        return out;
      });
    auto made = co_await vio::schedule_work<std::vector<sample_t>>(_loop, _pool, std::move(work));
    co_return std::move(made.front());
  }

private:
  struct link_t
  {
    dew_survey_t *survey;
  };
  struct release_t
  {
    void operator()(dew_request_t *request) const
    {
      dew_request_release(request);
    }
  };
  using request_t = std::unique_ptr<dew_request_t, release_t>;

  struct waiter_t
  {
    std::function<bool()> done;
    std::coroutine_handle<> handle;
  };

  void poll()
  {
    dew_pump_poll(_pump);
    // Going on may ask for more, or be the end of this.
    const auto link = _link;
    std::vector<std::coroutine_handle<>> ready;
    std::erase_if(_waiters,
                  [&](const waiter_t &waiter)
                  {
                    if (!waiter.done())
                      return false;
                    ready.push_back(waiter.handle);
                    return true;
                  });
    for (const auto handle : ready)
      handle.resume();
  }

  [[nodiscard]] auto until(std::function<bool()> done)
  {
    struct wait_t
    {
      dew_survey_t &survey;
      std::function<bool()> done;
      [[nodiscard]] bool await_ready() const
      {
        return done();
      }
      void await_suspend(std::coroutine_handle<> handle)
      {
        survey._waiters.push_back({std::move(done), handle});
      }
      void await_resume() const noexcept
      {
      }
    };
    return wait_t{*this, std::move(done)};
  }

  vio::task_t<std::expected<request_t, std::string>> ask(utm_t low, utm_t high, int level)
  {
    std::vector<const char *> names{"classification"};
    if (_shades)
      names.push_back("intensity");
    dew_region_request_t region{};
    region.aabb_min[0] = low.east;
    region.aabb_min[1] = low.north;
    region.aabb_min[2] = _info.aabb_min[2];
    region.aabb_max[0] = high.east;
    region.aabb_max[1] = high.north;
    region.aabb_max[2] = _info.aabb_max[2];
    region.lod_mode = dew_lod_level;
    region.lod = level;
    region.attribute_names = names.data();
    region.attribute_count = std::uint32_t(names.size());
    region.position_format = dew_position_r64_absolute;
    region.clip_mode = dew_clip_point;
    dew_error_t *error = nullptr;
    request_t request(dew_dataset_request_region(_dataset, &region, &error));
    if (!request)
      co_return std::unexpected(take_error(error));
    co_await until([asked = request.get()] { return dew_request_status(asked) != dew_request_pending; });
    if (dew_request_status(request.get()) != dew_request_completed)
    {
      dew_request_get_error(request.get(), &error);
      co_return std::unexpected(take_error(error));
    }
    co_return request;
  }

  template <typename T>
  static T value_at(const void *data, std::size_t i)
  {
    T out;
    std::memcpy(&out, static_cast<const std::byte *>(data) + i * sizeof(T), sizeof(T));
    return out;
  }

  void learn(const dew_request_result_t &result, int level)
  {
    _low = {1e300, 1e300};
    _high = {-1e300, -1e300};
    for (std::size_t i = 0; i < result.point_count; ++i)
    {
      const auto p = value_at<std::array<double, 3>>(result.buffers[0].data, i);
      _low = {std::min(_low.east, p[0]), std::min(_low.north, p[1])};
      _high = {std::max(_high.east, p[0]), std::max(_high.north, p[1])};
    }
    _level = level;
    _spacing = std::max(std::sqrt((_high.east - _low.east) * (_high.north - _low.north) / double(result.point_count)), 1e-3);
    _bounds = {{1, 1}, {0, 0}};
    for (int i = 0; i < 9; ++i)
    {
      const auto world = to_world(from_utm({_low.east + (_high.east - _low.east) * 0.5 * (i % 3), _low.north + (_high.north - _low.north) * 0.5 * (i / 3)}, _config.utm_zone));
      _bounds.low = {std::min(_bounds.low.x, world.x), std::min(_bounds.low.y, world.y)};
      _bounds.high = {std::max(_bounds.high.x, world.x), std::max(_bounds.high.y, world.y)};
    }
    if (_shades && result.buffers[2].type == dew_type_u16 && result.point_count > 0)
    {
      std::vector<std::uint16_t> all(result.point_count);
      std::memcpy(all.data(), result.buffers[2].data, all.size() * 2);
      std::ranges::sort(all);
      _dark = all[all.size() / 20];
      _bright = all[all.size() - 1 - all.size() / 20];
    }
    _shades = _bright > _dark;
  }

  // On the pool.
  void convert(const dew_request_result_t &result, std::size_t step, const mapping_t &mapping, double margin, std::vector<sample_t> &out) const
  {
    out.reserve(out.size() + result.point_count / step + 1);
    for (std::size_t i = 0; i < result.point_count; i += step)
    {
      const auto kind = kind_of(value_at<std::uint8_t>(result.buffers[1].data, i));
      if (!kind)
        continue;
      const auto p = value_at<std::array<double, 3>>(result.buffers[0].data, i);
      const auto [x, y] = mapping(p[0], p[1]);
      if (x < -margin || y < -margin || x > tile_units + margin || y > tile_units + margin)
        continue;
      std::uint8_t shade = 128;
      if (_shades)
        shade = std::uint8_t(std::clamp((value_at<std::uint16_t>(result.buffers[2].data, i) - _dark) * 255 / (_bright - _dark), 0, 255));
      out.push_back({x, y, float(p[2]), *kind, shade});
    }
  }

  vio::event_loop_t &_loop;
  vio::thread_pool_t &_pool;
  dew_survey_config_t _config;
  std::shared_ptr<link_t> _link;
  dew_pump_t *_pump;
  dew_dataset_t *_dataset = nullptr;
  dew_dataset_info_t _info{};
  bool _classes = false;
  bool _shades = false;
  int _dark = 0;
  int _bright = 0;
  utm_t _low, _high;
  bounds_t _bounds{};
  // At `_level` the points are so many metres apart, and at each level above it twice as many.
  int _level = 0;
  double _spacing = 1;
  std::vector<waiter_t> _waiters;
};
} // namespace

vio::task_t<std::expected<std::unique_ptr<survey_t>, std::string>> open_dew_survey(vio::event_loop_t &loop, vio::thread_pool_t &pool, dew_survey_config_t config)
{
  auto survey = std::make_unique<dew_survey_t>(loop, pool, std::move(config));
  if (auto opened = co_await survey->open(); !opened)
    co_return std::unexpected(opened.error());
  co_return survey;
}
} // namespace tessera
