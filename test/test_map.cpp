#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <map>
#include <set>

#include <vio/operation/sleep.h>
#include <vio/run.h>

#include "device.h"
#include "tessera/map.h"
#include "tile_writer.h"

using namespace tessera;
using namespace std::chrono_literals;

namespace
{
// Tiles with no network: the west half of each is water, and there is a town in the east.
struct fake_source_t final : tile_source_t
{
  vio::event_loop_t &loop;
  int most = 14;
  std::map<tile_id_t, int, decltype([](const tile_id_t &a, const tile_id_t &b) { return std::tie(a.z, a.x, a.y) < std::tie(b.z, b.x, b.y); })> asked;
  int failing = 0; // the next so many requests fail
  int at_once = 0;
  int at_once_most = 0;
  std::chrono::milliseconds slow{1};

  explicit fake_source_t(vio::event_loop_t &l)
    : loop(l)
  {
  }
  [[nodiscard]] int zoom_most() const noexcept override
  {
    return most;
  }
  vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t id, vio::cancellation_t *cancel) override
  {
    ++asked[id];
    at_once_most = std::max(at_once_most, ++at_once);
    const auto slept = co_await vio::sleep(loop, slow, cancel);
    --at_once;
    if (!slept)
      co_return std::unexpected(slept.error());
    if (failing > 0)
    {
      --failing;
      co_return std::unexpected(vio::error_t{.code = -1, .msg = "refused"});
    }
    writer::layer_t ocean{.name = "ocean"};
    ocean.add(3, {{{0, 0}, {2048, 0}, {2048, 4096}, {0, 4096}}});
    writer::layer_t places{.name = "place_labels"};
    places.add(1, {{{3000, 2000}}}, {{"kind", writer::layer_t::text("city")}, {"name", writer::layer_t::text("Byen")}});
    std::vector<std::byte> tile;
    ocean.write(tile);
    places.write(tile);
    co_return tile;
  }
};

// Draw until nothing is missing.
vio::task_t<frame_t> settle(vio::event_loop_t &loop, map_t &map, gpu::target_t target, const view_t &view)
{
  frame_t frame;
  for (int i = 0; i < 1000; ++i)
  {
    auto drawn = map.render(target, view);
    REQUIRE(drawn);
    frame = *drawn;
    if (frame.missing == 0)
      break;
    (void)co_await vio::sleep(loop, 2ms);
  }
  CHECK(frame.missing == 0);
  co_return frame;
}

// Every test in one place: a loop, a device, a map; closed at the end.
template <typename Function>
void with_map(map_config_t config, Function function)
{
  on_each_device(
    [&](gpu::device_t &device)
    {
      vio::run(
        [&](vio::event_loop_t &loop) -> vio::task_t<void>
        {
          fake_source_t source(loop);
          auto map = map_t::create(loop, device, source, config);
          REQUIRE_MESSAGE(map, (map ? "" : map.error()));
          const auto target = device.create_target({512, 512});
          REQUIRE(target);
          co_await function(loop, device, source, **map, *target);
          co_await (*map)->close();
        });
    });
}

std::array<int, 3> pixel(const std::vector<std::uint8_t> &picture, int x, int y)
{
  const auto *p = picture.data() + (std::size_t(y) * 512 + std::size_t(x)) * 4;
  return {p[0], p[1], p[2]};
}
} // namespace

TEST_CASE("map: tiles are loaded, drawn where they are, and named")
{
  map_config_t config;
  config.style = shortbread_light(); // whose water is one colour up to the shore
  with_map(std::move(config),
           [](vio::event_loop_t &loop, gpu::device_t &device, fake_source_t &source, map_t &map, gpu::target_t target) -> vio::task_t<void>
           {
             // The tile 6/33/18 fills the picture.
             const view_t view{.center = {33.5 / 64, 18.5 / 64}, .zoom = 6, .size = {512, 512}};
             const auto first = map.render(target, view);
             REQUIRE(first);
             CHECK(first->missing == first->wanted);
             CHECK(first->tiles == 0);
             const auto frame = co_await settle(loop, map, target, view);
             CHECK(frame.labels >= 1);
             CHECK(source.asked.contains({6, 33, 18}));
             CHECK(source.at_once_most <= 6);
             const auto picture = device.read(target);
             REQUIRE(picture);
             const auto water = pixel(*picture, 100, 400);
             const auto land = pixel(*picture, 300, 400);
             CHECK(water[2] > water[0] + 30);
             CHECK(std::abs(land[2] - land[0]) < 20);
             CHECK(pixel(*picture, 255, 400) == water);
             CHECK(pixel(*picture, 256, 400) == land);

             // Nothing has changed, so nothing is drawn; another look is.
             const auto again = map.render(target, view);
             REQUIRE(again);
             CHECK(again->times.render == 0);
             CHECK(again->draws == frame.draws);

             // The other look needs no tile again.
             const auto asked = source.asked;
             map.set_style(shortbread_dark());
             const auto dark = map.render(target, view);
             REQUIRE(dark);
             CHECK(dark->missing == 0);
             CHECK(dark->times.render > 0);
             CHECK(source.asked == asked);
             const auto night = device.read(target);
             REQUIRE(night);
             CHECK(pixel(*night, 300, 400)[0] < 60);
           });
}

TEST_CASE("map: a missing tile is stood in for, from outside and inside")
{
  with_map({},
           [](vio::event_loop_t &loop, gpu::device_t &device, fake_source_t &source, map_t &map, gpu::target_t target) -> vio::task_t<void>
           {
             const view_t away{.center = {33.5 / 64, 18.5 / 64}, .zoom = 6, .size = {512, 512}};
             (void)co_await settle(loop, map, target, away);
             source.slow = 10s;
             auto closer = away;
             closer.zoom = 7;
             const auto drawn = map.render(target, closer);
             REQUIRE(drawn);
             CHECK(drawn->missing == drawn->wanted);
             CHECK(drawn->tiles == drawn->wanted);
             // The parent, twice as large: its shore is still in the middle.
             const auto picture = device.read(target);
             REQUIRE(picture);
             CHECK(pixel(*picture, 250, 400) != pixel(*picture, 262, 400));
             auto further = away;
             further.zoom = 5;
             const auto out = map.render(target, further);
             REQUIRE(out);
             CHECK(out->missing == out->wanted);
             CHECK(out->tiles >= 1);
           });
}

TEST_CASE("map: a load that fails is tried again")
{
  with_map({},
           [](vio::event_loop_t &loop, gpu::device_t &, fake_source_t &source, map_t &map, gpu::target_t target) -> vio::task_t<void>
           {
             source.failing = 1;
             source.most = 0;
             int changes = 0;
             map.on_change([&] { ++changes; });
             const auto frame = co_await settle(loop, map, target, {.zoom = 0, .size = {512, 512}});
             CHECK(frame.failed == 1);
             CHECK_FALSE(map.last_failure().empty());
             CHECK(source.asked[{0, 0, 0}] == 2);
             CHECK(changes == 1);
           });
}

TEST_CASE("map: what is not shown goes when there is too much")
{
  map_config_t config;
  config.gpu_bytes = 1; // nothing but what is drawn
  with_map(std::move(config),
           [](vio::event_loop_t &loop, gpu::device_t &device, fake_source_t &, map_t &map, gpu::target_t target) -> vio::task_t<void>
           {
             for (int i = 0; i < 5; ++i)
             {
               const auto frame = co_await settle(loop, map, target, {.center = {(100.5 + 10 * i) / 256, 0.4}, .zoom = 8, .size = {512, 512}});
               CHECK(frame.kept == frame.wanted);
               CHECK(device.stats().buffer_bytes == frame.gpu_bytes);
             }
           });
}

TEST_CASE("map: closing while everything is loading")
{
  with_map({},
           [](vio::event_loop_t &, gpu::device_t &, fake_source_t &source, map_t &map, gpu::target_t target) -> vio::task_t<void>
           {
             source.slow = 1h;
             REQUIRE(map.render(target, {.center = {0.53, 0.53}, .zoom = 4, .size = {512, 512}, .scale = 0.25}));
             CHECK(source.at_once == 6);
             co_return;
           });
}

TEST_CASE("map: a style that needs other tiles gets them, however many were on their way")
{
  with_map({},
           [](vio::event_loop_t &loop, gpu::device_t &, fake_source_t &source, map_t &map, gpu::target_t target) -> vio::task_t<void>
           {
             source.slow = 20ms;
             const view_t view{.center = {0.53, 0.53}, .zoom = 4, .size = {512, 512}, .scale = 0.25};
             REQUIRE(map.render(target, view));
             CHECK(source.at_once == 6);
             auto other = shortbread_light();
             other.language = "de";
             map.set_style(std::move(other));
             (void)co_await settle(loop, map, target, view);
           });
}

// Only an address sanitizer sees this one fail.
TEST_CASE("map: closing with more to send than one frame takes")
{
  map_config_t config;
  config.upload_bytes = 1;
  with_map(std::move(config),
           [](vio::event_loop_t &loop, gpu::device_t &, fake_source_t &, map_t &map, gpu::target_t target) -> vio::task_t<void>
           {
             const view_t view{.center = {0.53, 0.53}, .zoom = 4, .size = {512, 512}, .scale = 0.25};
             REQUIRE(map.render(target, view));
             (void)co_await vio::sleep(loop, 200ms);
             const auto drawn = map.render(target, view);
             REQUIRE(drawn);
             CHECK(drawn->missing > 0);
           });
}
