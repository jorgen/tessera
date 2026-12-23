#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <numbers>
#include <vector>

#include <vio/operation/sleep.h>
#include <vio/run.h>

#include "device.h"
#include "ground.h"
#include "tessera/map.h"
#include "tessera/relief.h"
#include "tile_writer.h"

using namespace tessera;
using namespace std::chrono_literals;

namespace
{
constexpr bounds_t everywhere{{0, 0}, {1, 1}};
constexpr tile_id_t oslo{14, 8681, 4766};

view_t leant(double pitch, double bearing = 0.4)
{
  view_t view{.center = to_world({59.91, 10.75}), .zoom = 14.3, .bearing = bearing, .size = {900, 600}};
  view.pitch = pitch;
  return view;
}

std::vector<sample_t> plane(double (*height)(double, double), int step = 32)
{
  std::vector<sample_t> out;
  for (int y = -128; y <= tile_units + 128; y += step)
  {
    for (int x = -128; x <= tile_units + 128; x += step)
      out.push_back({float(x), float(y), float(height(x, y)), sample_kind_t::ground});
  }
  return out;
}

outlines_t house(int left, int top, int right, int bottom)
{
  outlines_t out;
  for (const auto &[x, y] : {std::pair{left, top}, {right, top}, {right, bottom}, {left, bottom}})
    out.corners.push_back({std::int16_t(x), std::int16_t(y)});
  out.rings = {4};
  out.buildings = {1};
  return out;
}
} // namespace

TEST_CASE("view: leant back, the center stays and a pixel is the same place there and back")
{
  for (const double pitch : {0.0, 0.3, 1.0})
  {
    auto view = leant(pitch);
    view.ground = 80;
    const auto middle = view.to_pixel(view.center);
    CHECK(middle.x == doctest::Approx(450));
    CHECK(middle.y == doctest::Approx(300));
    for (const pixel_t pixel : {pixel_t{10, 10}, pixel_t{890, 20}, pixel_t{450, 599}})
    {
      const auto back = view.to_pixel(view.to_world(pixel));
      CHECK(back.x == doctest::Approx(pixel.x));
      CHECK(back.y == doctest::Approx(pixel.y));
    }
    // project() and the matrix a GPU gets agree.
    const placed_tile_t tile{oslo, 0};
    const auto m = clip_matrix(view, tile);
    const auto seen = view.project({(oslo.x + 0.25) / 16384, (oslo.y + 0.5) / 16384}, 120);
    const auto at = [&](std::size_t row) { return m[row] * tile_units * 0.25 + m[4 + row] * tile_units * 0.5 + m[8 + row] * 120.0 + m[12 + row]; };
    CHECK(at(3) == doctest::Approx(seen.away).epsilon(1e-4));
    CHECK((at(0) / at(3) + 1) * 450 == doctest::Approx(seen.x).epsilon(1e-3));
    CHECK((at(1) / at(3) + 1) * 300 == doctest::Approx(seen.y).epsilon(1e-3));
  }
  // What is up is higher on the picture, and what is behind smaller.
  const auto view = leant(1);
  CHECK(view.project(view.center, 50).y < 300);
  CHECK(view.project(view.to_world({450, 10}), 0).away > 1.5);
  CHECK(view.project(view.to_world({450, 590}), 0).away < 1);
}

TEST_CASE("ground: every place that is seen is in a picture that is fine enough, and in a tile")
{
  for (const double pitch : {0.0, 0.2, 0.7, view_t::pitch_most})
  {
    for (const height_range_t heights : {height_range_t{0, 0}, height_range_t{-5, 180}})
    {
      auto view = leant(pitch);
      view.ground = heights.high * 0.3;
      CAPTURE(pitch);
      CAPTURE(heights.high);
      const auto pictures = ground_pictures(view, heights);
      REQUIRE_FALSE(pictures.empty());
      CHECK(pictures.size() <= 4);
      const auto tiles = cover_ground(view, 15, heights);
      int missed = 0;
      int coarse = 0;
      int untiled = 0;
      for (int i = 0; i < 21 * 21 * 3; ++i)
      {
        const pixel_t pixel{(i % 21) * 45.0, (i / 21 % 21) * 30.0};
        const double altitude = heights.low + (heights.high - heights.low) * (i / 441) / 2;
        // Down the line of sight to that height, a step at a time.
        world_t place = view.to_world(pixel);
        for (int step = 0; step < 60; ++step)
        {
          const auto seen = view.project(place, altitude);
          const auto from = view.to_pixel(place);
          place = view.to_world({from.x + (pixel.x - seen.x) * 0.7, from.y + (pixel.y - seen.y) * 0.7});
        }
        const auto seen = view.project(place, altitude);
        if (std::abs(seen.x - pixel.x) > 0.5 || std::abs(seen.y - pixel.y) > 0.5)
          continue;
        const auto *picture = &pictures.back();
        for (const auto &one : pictures)
        {
          if (seen.away <= one.to * 0.87)
          {
            picture = &one;
            break;
          }
        }
        const auto on = picture->view.to_pixel(place);
        missed += on.x < 0 || on.y < 0 || on.x > picture->view.size.width || on.y > picture->view.size.height;
        coarse += picture->view.scale * seen.away < view.scale * 0.85;
        const double count = std::exp2(15);
        untiled += std::ranges::find(tiles, placed_tile_t{{15, std::uint32_t(place.x * count), std::uint32_t(place.y * count)}, 0}) == tiles.end();
      }
      CHECK(missed == 0);
      CHECK(coarse == 0);
      CHECK(untiled == 0);
    }
  }
}

TEST_CASE("relief: the ground goes through its points, and over where there are none")
{
  auto samples = plane([](double x, double y) { return 20 + x / 100 - y / 200; });
  auto made = build_relief(oslo, samples, nullptr, everywhere);
  for (const auto &[x, y] : {std::pair{100.0, 200.0}, {2048.0, 2048.0}, {4000.0, 50.0}})
    CHECK(made.at(x, y) == doctest::Approx(20 + x / 100 - y / 200).epsilon(0.01));
  CHECK(made.vertices.size() == std::size_t(relief_t::vertex_count));
  CHECK(made.points.empty());
  // Uphill to the east it faces west.
  CHECK(made.vertices[33 * 65 + 33].look[0] < 128);

  // A lake in the middle, with no points.
  std::erase_if(samples, [](const sample_t &sample) { return std::hypot(sample.x - 2048, sample.y - 2048) < 700; });
  made = build_relief(oslo, samples, nullptr, everywhere);
  CHECK(std::abs(made.at(2048, 2048) - (20 + 20.48 - 10.24)) < 6);

  // One with none at all is as its parent.
  const auto parent = build_relief(oslo.ancestor(), plane([](double, double) { return 77.0; }), nullptr, everywhere);
  made = build_relief(oslo, {}, &parent, everywhere);
  CHECK(made.at(1000, 3000) == doctest::Approx(77));
  CHECK(relief_indices().size() == std::size_t(6 * (64 * 64 + 4 * 64)));
}

TEST_CASE("relief: what stands in an outline is a building's, and outside it a plant")
{
  auto samples = plane([](double, double) { return 10.0; });
  for (int i = 0; i < 100; ++i)
  {
    samples.push_back({1010.0f + float(i % 10) * 18, 1010.0f + float(i / 10) * 18, 25, sample_kind_t::other}); // the house
    samples.push_back({3000.0f + float(i % 10) * 18, 3000.0f + float(i / 10) * 18, 18, sample_kind_t::other}); // a tree
    samples.push_back({2000.0f + float(i), 500, 11.5f, sample_kind_t::other});                                 // cars
  }
  const auto outlines = house(1000, 1000, 1200, 1200);
  const footprints_t footprints(oslo, outlines);
  CHECK(footprints.built(oslo, 1100, 1100));
  CHECK_FALSE(footprints.built(oslo, 1300, 1100));
  // The same place in a tile inside.
  CHECK(footprints.built({15, oslo.x * 2, oslo.y * 2}, 2200, 2200));
  CHECK_FALSE(footprints.built({15, oslo.x * 2 + 1, oslo.y * 2}, 2200, 2200));
  const auto made = build_relief(oslo, samples, nullptr, everywhere, &footprints);
  CHECK(made.plants == 100);
  CHECK(made.others == 0);
  CHECK(made.points.size() == 200);

  const auto solids = build_solids(oslo, outlines, samples, everywhere);
  CHECK(solids.buildings == 1);
  CHECK(solids.high == doctest::Approx(25));
  CHECK(solids.low < 10);
  CHECK(solids.indices.size() == 6 + 4 * 6);
  // The wall to the north faces north.
  bool found = false;
  for (const auto &v : solids.vertices)
    found = found || (v.y == 1000 && v.look[1] < 10);
  CHECK(found);

  // Nobody measured it: it stays as it is on the map.
  CHECK(build_solids(oslo, house(100, 3000, 300, 3200), samples, everywhere).buildings == 0);
}

namespace
{
struct plain_source_t final : tile_source_t
{
  [[nodiscard]] int zoom_most() const noexcept override
  {
    return 14;
  }
  vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t, vio::cancellation_t *) override
  {
    writer::layer_t buildings{.name = "buildings"};
    buildings.add(3, {{{1024, 1024}, {3072, 1024}, {3072, 3072}, {1024, 3072}}});
    std::vector<std::byte> tile;
    buildings.write(tile);
    co_return tile;
  }
};

// A hill of 60 metres that is as high all over, with a block of 100 on it.
struct plain_survey_t final : survey_t
{
  int asked = 0;
  bool broken = false;
  [[nodiscard]] bounds_t bounds() const noexcept override
  {
    const double size = 1.0 / 16384;
    return {{(oslo.x - 1) * size, (oslo.y - 1) * size}, {(oslo.x + 2) * size, (oslo.y + 2) * size}};
  }
  vio::task_t<std::expected<std::vector<sample_t>, vio::error_t>> sample(tile_id_t tile, double, std::size_t, vio::cancellation_t *) override
  {
    ++asked;
    if (broken)
      co_return std::unexpected(vio::error_t{.code = -1, .msg = "unreadable"});
    auto out = plane([](double, double) { return 60.0; });
    for (auto &sample : out)
    {
      const double part = std::exp2(14 - tile.z);
      const double x = (tile.x + sample.x / tile_units) * part;
      const double y = (tile.y + sample.y / tile_units) * part;
      const double u = x - std::floor(x);
      const double v = y - std::floor(y);
      if (u > 0.25 && u < 0.75 && v > 0.25 && v < 0.75)
      {
        sample.z = 160;
        sample.kind = sample_kind_t::building;
      }
    }
    co_return out;
  }
};

void on_hills(bool broken, vio::task_t<void> (*test)(vio::event_loop_t &, gpu::device_t &, map_t &, gpu::target_t, plain_survey_t &))
{
  on_each_device(
    [&](gpu::device_t &device)
    {
      auto target = device.create_target({512, 512});
      REQUIRE(target);
      vio::run(
        [&](vio::event_loop_t &loop) -> vio::task_t<int>
        {
          plain_source_t source;
          plain_survey_t survey;
          survey.broken = broken;
          map_config_t config;
          config.survey = &survey;
          auto map = map_t::create(loop, device, source, std::move(config));
          REQUIRE(map);
          co_await test(loop, device, **map, *target, survey);
          co_await (*map)->close();
          co_return 0;
        });
      device.destroy(*target);
    });
}

vio::task_t<frame_t> settle(vio::event_loop_t &loop, map_t &map, gpu::target_t target, const view_t &view)
{
  frame_t out;
  for (int i = 0; i < 2000; ++i)
  {
    const auto frame = map.render(target, view);
    REQUIRE_MESSAGE(frame, (frame ? "" : frame.error()));
    out = *frame;
    if (out.missing + out.missing_relief == 0)
      break;
    (void)co_await vio::sleep(loop, 2ms);
  }
  co_return out;
}
} // namespace

TEST_CASE("map: with a survey there are hills, and buildings as high as they were measured")
{
  on_hills(false,
           [](vio::event_loop_t &loop, gpu::device_t &device, map_t &map, gpu::target_t target, plain_survey_t &survey) -> vio::task_t<void>
           {
             view_t view{.center = {(oslo.x + 0.5) / 16384, (oslo.y + 0.5) / 16384}, .zoom = 14, .size = {512, 512}};
             view.pitch = 1;
             CHECK(map.height(view.center) == 0);
             const auto frame = co_await settle(loop, map, target, view);
             CHECK(frame.missing_relief == 0);
             CHECK(frame.pictures > 1);
             CHECK(frame.scene_draws > 0);
             CHECK(std::abs(map.height({(oslo.x + 0.1) / 16384, (oslo.y + 0.1) / 16384}) - 60) < 1);
             CHECK(map.height({0.1, 0.1}) == 0);
             const auto asked = survey.asked;
             const auto solid = device.read(target);
             REQUIRE(solid);

             // Nothing has come and nothing moved: nothing is drawn.
             const auto again = map.render(target, view);
             REQUIRE(again);
             CHECK(again->times.render == 0);

             // Other looks need no other points.
             map.set_relief(relief_look_t::ground);
             REQUIRE(map.render(target, view));
             const auto bare = device.read(target);
             REQUIRE(bare);
             CHECK(*bare != *solid);
             map.set_relief(relief_look_t::points);
             REQUIRE(map.render(target, view));
             CHECK(*device.read(target) != *bare);
             map.set_relief(relief_look_t::none);
             REQUIRE(map.render(target, view));
             CHECK(map.height(view.center) == 0);
             CHECK(survey.asked == asked);
           });
}

TEST_CASE("map: a survey that cannot be read is a level map, and says so")
{
  on_hills(true,
           [](vio::event_loop_t &loop, gpu::device_t &, map_t &map, gpu::target_t target, plain_survey_t &survey) -> vio::task_t<void>
           {
             view_t view{.center = {(oslo.x + 0.5) / 16384, (oslo.y + 0.5) / 16384}, .zoom = 14, .size = {512, 512}};
             view.pitch = 0.8;
             const auto frame = co_await settle(loop, map, target, view);
             CHECK(frame.missing_relief == 0);
             CHECK(frame.scene_draws > 0);
             CHECK(map.last_failure().find("unreadable") != std::string::npos);
             CHECK(survey.asked < 20);
           });
}
