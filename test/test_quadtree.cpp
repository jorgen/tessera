#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <random>
#include <set>
#include <tuple>

#include "range_allocator.h"
#include "tessera/quadtree.h"

using namespace tessera;

TEST_CASE("tile: children, ancestors and quadrants agree")
{
  const tile_id_t id{14, 8680, 4765};
  CHECK(id.ancestor().contains(id));
  CHECK(id.contains(id));
  CHECK_FALSE(id.contains(id.ancestor()));
  for (int i = 0; i < 4; ++i)
  {
    CHECK(id.child(i).ancestor() == id);
    CHECK(id.child(i).quadrant_at(14) == i);
  }
  tile_id_t down{};
  for (int level = 0; level < id.z; ++level)
    down = down.child(id.quadrant_at(level));
  CHECK(down == id);
}

TEST_CASE("view: a place goes to a pixel and back, turned or not")
{
  view_t view{.center = to_world({59.91, 10.75}), .zoom = 13.7, .bearing = 0.6, .size = {900, 600}, .scale = 1.5};
  const auto there = view.to_world({123, 456});
  const auto back = view.to_pixel(there);
  CHECK(back.x == doctest::Approx(123));
  CHECK(back.y == doctest::Approx(456));
  const auto place = to_lat_lon(to_world({59.91, 10.75}));
  CHECK(place.lat == doctest::Approx(59.91));
  CHECK(place.lon == doctest::Approx(10.75));

  view.zoom_about({123, 456}, 15);
  CHECK(view.to_pixel(there).x == doctest::Approx(123).epsilon(1e-6));
  view.turn_about({123, 456}, -1);
  CHECK(view.to_pixel(there).y == doctest::Approx(456).epsilon(1e-6));
}

TEST_CASE("cover: every pixel is in exactly one tile, and every tile shows")
{
  std::mt19937 random(7);
  const auto pick = [&](double low, double high) { return std::uniform_real_distribution<double>(low, high)(random); };
  for (int round = 0; round < 60; ++round)
  {
    view_t view{.center = {pick(0, 1), pick(0, 1)}, .zoom = pick(0, 17), .bearing = pick(-3, 3), .size = {800, 500}, .scale = pick(1, 2)};
    view.normalize();
    const auto tiles = cover(view, 14);
    std::set<std::tuple<int, std::uint32_t, std::uint32_t>> unique;
    for (const auto &[id, wrap] : tiles)
      CHECK(unique.emplace(wrap, id.x, id.y).second);
    const int z = std::min(int(view.zoom), 14);
    const double across = std::exp2(z);
    for (int i = 0; i < 200; ++i)
    {
      const auto world = view.to_world({pick(0, 800), pick(0, 500)});
      if (world.y < 0 || world.y >= 1)
        continue;
      const double wrap = std::floor(world.x);
      CHECK(unique.contains({int(wrap), std::uint32_t((world.x - wrap) * across), std::uint32_t(world.y * across)}));
    }
  }
}

TEST_CASE("cover: a turned view does not ask for what is only in the box around it")
{
  view_t view{.center = {0.5, 0.5}, .zoom = 10, .bearing = std::numbers::pi / 4, .size = {4000, 200}};
  // The box round a long picture at 45 degrees is some 6 by 6 tiles; the picture crosses far fewer.
  CHECK(cover(view, 14).size() < 20);
}

TEST_CASE("quadtree: against a list of the same tiles")
{
  std::mt19937 random(3);
  quadtree_t<int> tree;
  std::vector<tile_id_t> have;
  const auto any = [&]
  {
    const auto z = std::uint8_t(random() % 7);
    return tile_id_t{z, std::uint32_t(random() % (1u << z)), std::uint32_t(random() % (1u << z))};
  };
  for (int round = 0; round < 3000; ++round)
  {
    const auto id = any();
    const auto it = std::ranges::find(have, id);
    if (it == have.end())
    {
      tree.insert(id, round);
      have.push_back(id);
    }
    else
    {
      tree.erase(id);
      have.erase(it);
    }
    REQUIRE(tree.size() == have.size());
    const auto ask = any();
    CHECK((tree.find(ask) != nullptr) == (std::ranges::find(have, ask) != have.end()));
    CHECK(tree.any_within(ask) == std::ranges::any_of(have, [&](const auto &h) { return ask.contains(h); }));
    std::optional<tile_id_t> nearest;
    for (const auto &h : have)
    {
      if (h.contains(ask) && (!nearest || h.z > nearest->z))
        nearest = h;
    }
    CHECK(tree.nearest(ask) == nearest);
  }
  while (!have.empty())
  {
    tree.erase(have.back());
    have.pop_back();
  }
  CHECK(tree.nodes() == 1);
}

TEST_CASE("stand_ins: what is loaded inside, and the parent for the rest")
{
  quadtree_t<int> tree;
  const tile_id_t wanted{5, 10, 11};
  CHECK(stand_ins(tree, {{wanted}}).empty());

  tree.insert(wanted.ancestor(2), 0);
  CHECK(stand_ins(tree, {{wanted}}) == std::vector<stand_in_t>{{wanted.ancestor(2), wanted}});

  tree.insert(wanted.child(1), 0);
  CHECK(stand_ins(tree, {{wanted}}) == std::vector<stand_in_t>{{wanted.ancestor(2), wanted.child(0)}, {wanted.child(1), wanted.child(1)}, {wanted.ancestor(2), wanted.child(2)}, {wanted.ancestor(2), wanted.child(3)}});

  tree.insert(wanted, 0);
  CHECK(stand_ins(tree, {{wanted, 1}}) == std::vector<stand_in_t>{{wanted, wanted, 1}});
}

TEST_CASE("range allocator: nothing overlaps, and all of it comes back")
{
  using gpu::range_allocator_t;
  std::mt19937 random(5);
  range_allocator_t ranges(1 << 16);
  std::map<std::uint64_t, std::uint64_t> used;
  for (int round = 0; round < 5000; ++round)
  {
    if (random() % 2 == 0)
    {
      const std::uint64_t size = 1 + random() % 3000;
      const std::uint64_t alignment = 1ull << (random() % 9);
      if (const auto at = ranges.allocate(size, alignment))
      {
        CHECK(*at % alignment == 0);
        CHECK(*at + size <= 1 << 16);
        const auto next = used.lower_bound(*at);
        CHECK((next == used.end() || *at + size <= next->first));
        CHECK((next == used.begin() || std::prev(next)->first + std::prev(next)->second <= *at));
        used.emplace(*at, size);
      }
    }
    else if (!used.empty())
    {
      const auto it = std::next(used.begin(), long(random() % used.size()));
      ranges.free(it->first);
      used.erase(it);
    }
  }
  for (const auto &[at, size] : used)
    ranges.free(at);
  CHECK(ranges.empty());
  CHECK(ranges.allocate(1 << 16, 256) == 0);
}
