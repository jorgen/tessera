#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <functional>
#include <numbers>
#include <vector>

#include <vio/operation/sleep.h>
#include <vio/run.h>

#include "device.h"
#include "ground.h"
#include "terrain.h"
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
// A house 30 metres to a side on level ground of 10, measured about every metre.
solids_t roofed(const std::function<float(float, float)> &roof)
{
  auto samples = plane([](double, double) { return 10.0; });
  for (float y = 1003; y < 1200; y += 7)
  {
    for (float x = 1003; x < 1200; x += 7)
      samples.push_back({x, y, roof(x, y), sample_kind_t::other});
  }
  // A chimney and a tree over a corner, which are of no roof.
  for (int i = 0; i < 6; ++i)
  {
    samples.push_back({1050.0f + float(i % 2), 1050.0f + float(i), 29, sample_kind_t::other});
    samples.push_back({1195.0f - float(i * 3), 1195.0f - float(i % 3), 31.0f + float(i), sample_kind_t::other});
  }
  return build_solids(oslo, house(1000, 1000, 1200, 1200), samples, everywhere);
}

bool is_roof(const gpu::solid_vertex_t &v)
{
  return v.look[2] > 129;
}
} // namespace

TEST_CASE("relief: a roof has the slopes that were measured")
{
  // A ridge from north to south.
  const auto gable = [](float x, float) { return 26.0f - std::abs(x - 1100) * 0.06f; };
  const auto made = roofed(gable);
  REQUIRE(made.buildings == 1);
  CHECK(made.high == doctest::Approx(26).epsilon(0.01));
  bool ridge = false;
  bool west = false;
  bool east = false;
  for (const auto &v : made.vertices)
  {
    if (!is_roof(v))
      continue;
    CHECK(std::abs(v.z - gable(v.x, v.y)) < 0.3f);
    ridge = ridge || std::abs(v.x - 1100) <= 2;
    west = west || v.look[0] < 100;
    east = east || v.look[0] > 156;
  }
  CHECK(ridge);
  CHECK(west);
  CHECK(east);

  // Four slopes that meet in a ridge shorter than the house, or in a point.
  const auto hipped = [](float x, float y) { return 26.0f - std::max(std::abs(x - 1100), std::abs(y - 1100)) * 0.06f; };
  const auto tent = roofed(hipped);
  REQUIRE(tent.buildings == 1);
  for (const auto &v : tent.vertices)
  {
    if (is_roof(v))
      CHECK(std::abs(v.z - hipped(v.x, v.y)) < 0.5f);
  }
}

TEST_CASE("relief: a wing with a ridge of its own meets the roof in valleys, and nothing is cut beside them")
{
  // One ridge from west to east, and one from its middle to the south.
  const auto main = [](float, float y) { return 26.0f - std::abs(y - 1080) * 0.06f; };
  const auto wing = [](float x, float y) { return y < 1080 ? 0.0f : 24.5f - std::abs(x - 1090) * 0.09f; };
  const auto both = [&](float x, float y) { return std::max(main(x, y), wing(x, y)); };
  // As uneven as points out of photographs are.
  const auto made = roofed([&](float x, float y) { return both(x, y) + 0.08f * std::sin(x * 12.9898f + y * 78.233f); });
  REQUIRE(made.buildings == 1);
  int corners = 0;
  for (const auto &v : made.vertices)
  {
    if (!is_roof(v))
      continue;
    ++corners;
    CAPTURE(v.x);
    CAPTURE(v.y);
    CHECK(std::abs(v.z - both(v.x, v.y)) < 0.5f);
  }
  CHECK(corners < 40);
}

TEST_CASE("relief: a house of two heights has a wall between them")
{
  const auto made = roofed([](float x, float) { return x < 1080 ? 18.0f : 25.0f; });
  REQUIRE(made.buildings == 1);
  int low = 0;
  int high = 0;
  int between = 0;
  for (const auto &v : made.vertices)
  {
    if (is_roof(v))
    {
      low += std::abs(v.z - 18) < 0.05f;
      high += std::abs(v.z - 25) < 0.05f;
      // It is midway between the last points of one and the first of the other.
      CHECK((v.x < 1076) <= (v.z < 18.1f));
      CHECK((v.x > 1077) <= (v.z > 24.9f));
    }
    // To the west, over the lower part.
    else if (std::abs(v.x - 1080) < 5 && v.look[0] < 10)
      ++between;
  }
  CHECK(low >= 4);
  CHECK(high >= 4);
  CHECK(between >= 4);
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
  bool sorted = true; // whether it knows the ground from the rest
  [[nodiscard]] bool has_ground() const noexcept override
  {
    return sorted;
  }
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
      if (!sorted)
        sample.kind = sample_kind_t::other;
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

namespace
{
// A picture of heights, as PNG allows them to be without packing anything. Its rows take turns at the
// filters there are.
std::vector<std::byte> picture_of(double (*height)(int, int))
{
  std::vector<std::uint8_t> raw;
  std::vector<std::uint8_t> above(768);
  for (int y = 0; y < terrain_side; ++y)
  {
    std::vector<std::uint8_t> row;
    for (int x = 0; x < terrain_side; ++x)
    {
      const auto v = std::uint32_t(std::lround((height(x, y) + 32768) * 256));
      for (const int shift : {16, 8, 0})
        row.push_back(std::uint8_t(v >> shift));
    }
    const int filter = y % 5;
    raw.push_back(std::uint8_t(filter));
    for (std::size_t i = 0; i < row.size(); ++i)
    {
      const int a = i >= 3 ? row[i - 3] : 0;
      const int b = above[i];
      const int c = i >= 3 ? above[i - 3] : 0;
      const int p = a + b - c;
      const int nearest = std::abs(p - a) <= std::abs(p - b) && std::abs(p - a) <= std::abs(p - c) ? a : std::abs(p - b) <= std::abs(p - c) ? b : c;
      const int guesses[] = {0, a, b, (a + b) / 2, nearest};
      raw.push_back(std::uint8_t(row[i] - guesses[filter]));
    }
    above = row;
  }
  std::vector<std::uint8_t> packed{0x78, 0x01};
  std::uint32_t one = 1;
  std::uint32_t two = 0;
  for (const auto v : raw)
  {
    one = (one + v) % 65521;
    two = (two + one) % 65521;
  }
  for (std::size_t at = 0; at < raw.size(); at += 65535)
  {
    const auto size = std::min<std::size_t>(raw.size() - at, 65535);
    packed.insert(packed.end(), {std::uint8_t(at + size == raw.size()), std::uint8_t(size), std::uint8_t(size >> 8), std::uint8_t(~size), std::uint8_t(~size >> 8)});
    packed.insert(packed.end(), raw.begin() + std::ptrdiff_t(at), raw.begin() + std::ptrdiff_t(at + size));
  }
  std::vector<std::uint8_t> out{0x89, 'P', 'N', 'G', 13, 10, 26, 10};
  const auto number = [](std::vector<std::uint8_t> &to, std::uint32_t v)
  {
    for (const int shift : {24, 16, 8, 0})
      to.push_back(std::uint8_t(v >> shift));
  };
  number(packed, two << 16 | one);
  const auto chunk = [&](const char *name, const std::vector<std::uint8_t> &body)
  {
    number(out, std::uint32_t(body.size()));
    out.insert(out.end(), name, name + 4);
    out.insert(out.end(), body.begin(), body.end());
    number(out, 0); // nobody looks at the sum
  };
  chunk("IHDR", {0, 0, 1, 0, 0, 0, 1, 0, 8, 2, 0, 0, 0});
  // In two parts, as they may come.
  const auto half = packed.begin() + std::ptrdiff_t(packed.size() / 2);
  chunk("IDAT", {packed.begin(), half});
  chunk("IDAT", {half, packed.end()});
  chunk("IEND", {});
  std::vector<std::byte> bytes;
  for (const auto v : out)
    bytes.push_back(std::byte(v));
  return bytes;
}

// The world goes up to the east by a metre for each pixel of zoom 12.
struct slope_source_t final : tile_source_t
{
  int asked = 0;
  int failures = 0; // so many first
  [[nodiscard]] int zoom_most() const noexcept override
  {
    return 15;
  }
  vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t tile, vio::cancellation_t *) override
  {
    ++asked;
    if (failures > 0)
    {
      --failures;
      co_return std::unexpected(vio::error_t{.code = -1, .msg = "no network"});
    }
    static double left, step;
    step = std::exp2(12 - tile.z);
    left = (double(tile.x) * std::exp2(-tile.z) * 4096 - 2170) * 256;
    co_return picture_of([](int x, int) { return left + (x + 0.5) * step; });
  }
};

double slope_at(world_t world)
{
  return std::max((world.x * 4096 - 2170) * 256, 0.0);
}

void with_terrain(int failures, survey_t *survey, vio::task_t<void> (*test)(vio::event_loop_t &, map_t &, gpu::target_t, slope_source_t &))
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
          slope_source_t terrain;
          terrain.failures = failures;
          map_config_t config;
          config.terrain = &terrain;
          config.survey = survey;
          auto map = map_t::create(loop, device, source, std::move(config));
          REQUIRE(map);
          co_await test(loop, **map, *target, terrain);
          co_await (*map)->close();
          co_return 0;
        });
      device.destroy(*target);
    });
}
} // namespace

TEST_CASE("terrain: a picture's colours are heights, and the sea is level")
{
  const auto read = read_terrain(picture_of([](int x, int y) { return x * 3.5 + y * 0.25 - 100; }));
  REQUIRE_MESSAGE(read, (read ? "" : read.error()));
  REQUIRE(read->size() == 65536);
  for (const auto &[x, y] : {std::pair{255, 0}, {100, 1}, {77, 2}, {200, 3}, {31, 254}, {255, 255}})
    CHECK((*read)[std::size_t(y * 256 + x)] == doctest::Approx(x * 3.5 + y * 0.25 - 100));
  CHECK((*read)[0] == 0);

  auto broken = picture_of([](int, int) { return 1.0; });
  CHECK_FALSE(read_terrain(std::span(broken).first(5000)));
  CHECK_FALSE(read_terrain(std::span(broken).first(20)));
  broken[100] = std::byte(77);
  broken[broken.size() - 40] = std::byte(77);
  CHECK_FALSE(read_terrain(broken));
  broken[25] = std::byte(3);
  CHECK_FALSE(read_terrain(broken));
}

TEST_CASE("relief: at its end a survey goes over into the land round it")
{
  land_t land;
  land.heights.assign(std::size_t(land_t::wide) * land_t::wide, 40.0f);
  auto samples = plane([](double, double) { return 100.0; });
  for (int i = 0; i < 100; ++i)
    samples.push_back({4000.0f + float(i % 10) * 18, 4000.0f + float(i / 10) * 18, 130, sample_kind_t::other});
  // The survey ends in the middle of the tile.
  const double size = 1.0 / 16384;
  const bounds_t half{{(oslo.x + 0.4) * size, (oslo.y - 1) * size}, {(oslo.x + 2) * size, (oslo.y + 2) * size}};
  CHECK_FALSE(all_inside(oslo, half));
  CHECK(all_inside(oslo, everywhere));
  const auto made = build_relief(oslo, samples, nullptr, half, nullptr, &land);
  CHECK(made.at(1000, 4000) == doctest::Approx(40));
  CHECK(made.at(8000, 4000) == doctest::Approx(100));
  CHECK(made.at(4090, 4000) > 45);
  CHECK(made.at(4090, 4000) < 95);
  // Trees along the end are as high as anywhere, or not there.
  auto wood = samples;
  for (int x = 3300; x < 8000; x += 7)
    wood.push_back({float(x), 2000.0f + float(x % 97), 112, sample_kind_t::plant});
  const auto trees = build_relief(oslo, wood, nullptr, half, nullptr, &land);
  CHECK(trees.plants > 300);
  for (const auto &point : std::span(trees.points).first(trees.plants))
    CHECK(std::abs(point.z - trees.at(point.x, point.y) - 12) < 3);
  // A house there is as much over the ground as it is in the world.
  const auto solids = build_solids(oslo, house(3990, 3990, 4190, 4190), samples, half, &land);
  REQUIRE(solids.buildings == 1);
  CHECK(solids.high - made.at(4090, 4090) == doctest::Approx(30).epsilon(0.05));
  // Nothing but land.
  CHECK(build_relief(oslo, {}, nullptr, bounds_t{}, nullptr, &land).at(3000, 3000) == doctest::Approx(40));
}

TEST_CASE("map: the world has hills without a survey, out of few pictures")
{
  with_terrain(0, nullptr,
               [](vio::event_loop_t &loop, map_t &map, gpu::target_t target, slope_source_t &terrain) -> vio::task_t<void>
               {
                 view_t view{.center = {(oslo.x + 0.5) / 16384, (oslo.y + 0.5) / 16384}, .zoom = 14, .size = {512, 512}};
                 view.pitch = 0.9;
                 const auto frame = co_await settle(loop, map, target, view);
                 CHECK(frame.missing_relief == 0);
                 CHECK(frame.scene_draws > 0);
                 CHECK(map.last_failure().empty());
                 for (const double x : {0.0, 0.3, 0.999, 1.2})
                 {
                   const world_t place{(oslo.x + x) / 16384, (oslo.y + 0.4) / 16384};
                   CHECK(map.height(place) == doctest::Approx(slope_at(place)).epsilon(0.002));
                 }
                 CHECK(terrain.asked < 12);
                 // Drawn once and for all.
                 const auto again = map.render(target, view);
                 REQUIRE(again);
                 CHECK(again->times.render == 0);
                 // From far away the world is one flat picture.
                 view.zoom = 3;
                 view.pitch = 0;
                 CHECK((co_await settle(loop, map, target, view)).pictures == 0);
               });
}

TEST_CASE("map: a view that knows only of mountains higher than its camera still looks for its own ground")
{
  with_terrain(0, nullptr,
               [](vio::event_loop_t &loop, map_t &map, gpu::target_t target, slope_source_t &) -> vio::task_t<void>
               {
                 // Far to the east the ground is thousands of metres up. The camera is told that it is at 0.
                 view_t view{.center = {(oslo.x + 160.5) / 16384, (oslo.y + 0.5) / 16384}, .zoom = 15, .size = {512, 512}};
                 view.pitch = 1;
                 for (int i = 0; i < 200; ++i)
                 {
                   const auto frame = map.render(target, view);
                   REQUIRE(frame);
                   REQUIRE(frame->wanted > 0);
                   (void)co_await vio::sleep(loop, 1ms);
                 }
                 view.ground = map.height(view.center);
                 CHECK(view.ground > 8000);
                 CHECK((co_await settle(loop, map, target, view)).tiles > 0);
               });
}

TEST_CASE("map: heights that did not come are asked for again")
{
  with_terrain(3, nullptr,
               [](vio::event_loop_t &loop, map_t &map, gpu::target_t target, slope_source_t &) -> vio::task_t<void>
               {
                 view_t view{.center = {(oslo.x + 0.5) / 16384, (oslo.y + 0.5) / 16384}, .zoom = 14, .size = {512, 512}};
                 (void)co_await settle(loop, map, target, view);
                 CHECK(map.last_failure().find("no network") != std::string::npos);
                 for (int i = 0; i < 600 && std::abs(map.height(view.center) - slope_at(view.center)) > 1; ++i)
                 {
                   REQUIRE(map.render(target, view));
                   (void)co_await vio::sleep(loop, 5ms);
                 }
                 CHECK(map.height(view.center) == doctest::Approx(slope_at(view.center)).epsilon(0.002));
               });
}

TEST_CASE("map: a survey stands in the world's terrain, and does without it")
{
  for (const int failures : {0, 1000000})
  {
    plain_survey_t survey;
    static bool land;
    land = failures == 0;
    with_terrain(failures, &survey,
                 [](vio::event_loop_t &loop, map_t &map, gpu::target_t target, slope_source_t &) -> vio::task_t<void>
                 {
                   view_t view{.center = {(oslo.x + 0.5) / 16384, (oslo.y + 0.5) / 16384}, .zoom = 14, .size = {512, 512}};
                   view.pitch = 0.9;
                   (void)co_await settle(loop, map, target, view);
                   CHECK(std::abs(map.height({(oslo.x + 0.1) / 16384, (oslo.y + 0.1) / 16384}) - 60) < 1);
                   // Outside the survey.
                   const world_t place{(oslo.x + 0.5) / 16384, (oslo.y - 1.3) / 16384};
                   if (land)
                     CHECK(map.height(place) == doctest::Approx(slope_at(place)).epsilon(0.002));
                 });
  }
}

TEST_CASE("map: a survey that does not know the ground stands on the world's")
{
  // The second time the heights come late: the ground waits for them, and is not the sea's.
  for (const int failures : {0, 3})
  {
    plain_survey_t survey;
    survey.sorted = false;
    with_terrain(failures, &survey,
                 [](vio::event_loop_t &loop, map_t &map, gpu::target_t target, slope_source_t &) -> vio::task_t<void>
                 {
                   view_t view{.center = {(oslo.x + 0.5) / 16384, (oslo.y + 0.5) / 16384}, .zoom = 14, .size = {512, 512}};
                   view.pitch = 0.9;
                   const auto found = [&](world_t place) { return std::abs(map.height(place) - slope_at(place)) < 2; };
                   const world_t inside{(oslo.x + 0.1) / 16384, (oslo.y + 0.1) / 16384};
                   for (int i = 0; i < 1000 && !(found(view.center) && found(inside)); ++i)
                   {
                     REQUIRE(map.render(target, view));
                     (void)co_await vio::sleep(loop, 5ms);
                   }
                   // In the open and under the block alike, whatever the points say.
                   CHECK(map.height(inside) == doctest::Approx(slope_at(inside)).epsilon(0.002));
                   CHECK(map.height(view.center) == doctest::Approx(slope_at(view.center)).epsilon(0.002));
                 });
  }
}
