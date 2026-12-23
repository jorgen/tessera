#include <doctest/doctest.h>

#include <random>

#include "tessera/mvt.h"
#include "tile_writer.h"

using namespace tessera;

namespace
{
writer::bytes_t sample()
{
  writer::layer_t roads{.name = "streets", .extent = 2048};
  roads.add(2, {{{0, 0}, {100, -50}, {100, 200}}, {{5, 5}, {6, 6}}}, {{"kind", writer::layer_t::text("primary")}, {"bridge", writer::layer_t::flag(true)}, {"lanes", writer::layer_t::number(4)}});
  writer::layer_t water{.name = "ocean"};
  water.add(3, {{{0, 0}, {10, 0}, {10, 10}, {0, 10}}});
  writer::bytes_t tile;
  roads.write(tile);
  water.write(tile);
  return tile;
}
} // namespace

TEST_CASE("mvt: layers, tags and geometry")
{
  const auto bytes = sample();
  const auto layers = mvt::read(bytes);
  REQUIRE(layers);
  REQUIRE(layers->size() == 2);
  const auto &roads = layers->front();
  CHECK(roads.name == "streets");
  CHECK(roads.extent == 2048);
  REQUIRE(roads.features.size() == 1);
  const auto &road = roads.features.front();
  CHECK(road.type == mvt::geometry_t::lines);
  CHECK(roads.find(road, "kind") == mvt::value_t(std::string_view("primary")));
  CHECK(roads.find(road, "bridge") == mvt::value_t(true));
  CHECK(roads.find(road, "lanes") == mvt::value_t(4.0));
  CHECK(roads.find(road, "surface") == mvt::value_t());
  mvt::parts_t parts;
  REQUIRE(mvt::read_geometry(road, parts));
  CHECK(parts.points == std::vector<mvt::point_t>{{0, 0}, {100, -50}, {100, 200}, {5, 5}, {6, 6}});
  CHECK(parts.ends == std::vector<std::uint32_t>{3, 5});

  REQUIRE(mvt::read_geometry(layers->back().features.front(), parts));
  REQUIRE(parts.size() == 1);
  CHECK(mvt::signed_area(parts[0]) == 200);
}

TEST_CASE("mvt: a tile that is cut short or garbled is an error or a tile, never worse")
{
  const auto bytes = sample();
  const auto go_through = [](const writer::bytes_t &broken)
  {
    if (const auto layers = mvt::read(broken))
    {
      for (const auto &layer : *layers)
      {
        for (const auto &feature : layer.features)
        {
          (void)layer.find(feature, "kind");
          mvt::parts_t parts;
          if (mvt::read_geometry(feature, parts))
          {
            for (std::size_t i = 0; i < parts.size(); ++i)
              (void)mvt::signed_area(parts[i]);
          }
        }
      }
    }
  };
  for (std::size_t size = 0; size < bytes.size(); ++size)
    go_through({bytes.begin(), bytes.begin() + std::ptrdiff_t(size)});
  std::mt19937 random(11);
  for (int round = 0; round < 20000; ++round)
  {
    auto broken = bytes;
    for (int i = 0; i < 3; ++i)
      broken[random() % broken.size()] = std::byte(random());
    go_through(broken);
  }
  CHECK_FALSE(mvt::read(std::vector{std::byte{0x1f}, std::byte{0x8b}, std::byte{8}}));
}
