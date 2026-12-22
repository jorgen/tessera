#include <doctest/doctest.h>

#include <cmath>
#include <numeric>

#include "tessera/geometry.h"
#include "tile_writer.h"

using namespace tessera;

namespace
{
// Twice the area of a fill's triangles: what they cover, when none overlap.
double area_of(const tile_mesh_t &mesh, std::size_t shape)
{
  double area = 0;
  const auto &range = mesh.shapes[shape];
  for (std::uint32_t i = range.first; i < range.first + range.count; i += 3)
  {
    const auto &a = mesh.vertices[mesh.indices[i]];
    const auto &b = mesh.vertices[mesh.indices[i + 1]];
    const auto &c = mesh.vertices[mesh.indices[i + 2]];
    area += std::abs(double(b.x - a.x) * (c.y - a.y) - double(c.x - a.x) * (b.y - a.y));
  }
  return area;
}

double length_of(const tile_mesh_t &mesh, std::size_t shape)
{
  double length = 0;
  const auto &range = mesh.shapes[shape];
  for (std::uint32_t i = range.first; i < range.first + range.count; ++i)
    length += std::hypot(mesh.segments[i].x1 - mesh.segments[i].x0, mesh.segments[i].y1 - mesh.segments[i].y0);
  return length;
}

style_t plain()
{
  style_t style;
  style.shapes = {{shape_kind_t::fill, {.layer = "water"}}, {shape_kind_t::line, {.layer = "roads", .kinds = {"big"}, .flags = {{"tunnel", false}}}}, {shape_kind_t::line, {.layer = "borders", .admin_level = 2}}};
  style.labels = {{.filter = {.layer = "names"}}, {.filter = {.layer = "road_names"}, .along = true}};
  return style;
}

tile_mesh_t build(const std::vector<writer::layer_t> &layers)
{
  writer::bytes_t tile;
  for (const auto &layer : layers)
    layer.write(tile);
  auto mesh = build_tile(tile, plain());
  REQUIRE(mesh);
  return std::move(*mesh);
}
} // namespace

TEST_CASE("geometry: a polygon with a hole, and what is outside the tile")
{
  writer::layer_t water{.name = "water"};
  // 1000 a side with a hole of 200, then one half of which is outside, then one that is all outside
  // with a hole, then one after that.
  water.add(3, {{{100, 100}, {1100, 100}, {1100, 1100}, {100, 1100}},
                {{300, 300}, {300, 500}, {500, 500}, {500, 300}},
                {{-100, 2000}, {100, 2000}, {100, 2100}, {-100, 2100}},
                {{-900, 0}, {-100, 0}, {-100, 900}, {-900, 900}},
                {{-800, 100}, {-800, 200}, {-700, 200}, {-700, 100}},
                {{3000, 3000}, {3100, 3000}, {3100, 3100}, {3000, 3100}}});
  const auto mesh = build({water});
  // The extent is 4096 and a tile is 8192 units, so an area is four times as large, and it is twice.
  CHECK(area_of(mesh, 0) == doctest::Approx(8.0 * (1000 * 1000 - 200 * 200 + 100 * 100 + 100 * 100)));
  for (const auto &v : mesh.vertices)
  {
    CHECK(v.x >= 0);
    CHECK(v.x <= tile_units);
  }
}

TEST_CASE("geometry: a wood with 22500 clearings takes no minutes")
{
  // Holes across the lines it is halved at, and more than earcut can take in one piece: before it was
  // halved, a tile like this kept a thread for minutes.
  std::vector<writer::part_t> rings = {{{0, 0}, {4050, 0}, {4050, 4050}, {0, 4050}}};
  for (int y = 0; y < 150; ++y)
  {
    for (int x = 0; x < 150; ++x)
    {
      const int left = 5 + x * 27;
      const int top = 5 + y * 27;
      rings.push_back({{left, top}, {left, top + 13}, {left + 13, top + 13}, {left + 13, top}});
    }
  }
  writer::layer_t water{.name = "water"};
  water.add(3, rings);
  const auto mesh = build({water});
  CHECK(area_of(mesh, 0) == doctest::Approx(8.0 * (4050.0 * 4050 - 22500.0 * 13 * 13)));
}

TEST_CASE("geometry: lines are cut at the sides and chosen by their tags")
{
  using layer_t = writer::layer_t;
  layer_t roads{.name = "roads"};
  roads.add(2, {{{-100, 50}, {200, 50}}}, {{"kind", layer_t::text("big")}});
  roads.add(2, {{{0, 0}, {500, 0}}}, {{"kind", layer_t::text("big")}, {"tunnel", layer_t::flag(true)}});
  roads.add(2, {{{0, 0}, {500, 0}}}, {{"kind", layer_t::text("small")}});
  layer_t borders{.name = "borders"};
  borders.add(2, {{{0, 0}, {30, 40}}}, {{"admin_level", layer_t::number(2)}});
  borders.add(2, {{{0, 0}, {300, 400}}}, {{"admin_level", layer_t::number(4)}});
  const auto mesh = build({roads, borders});
  CHECK(length_of(mesh, 1) == doctest::Approx(400));
  CHECK(length_of(mesh, 2) == doctest::Approx(100));

  // Out through one side, round a corner outside, and in through another: two pieces.
  layer_t bent{.name = "roads"};
  bent.add(2, {{{100, 100}, {-100, 100}, {-100, -100}, {100, -100}, {100, 100}}}, {{"kind", layer_t::text("big")}});
  const auto two = build({bent});
  CHECK(two.shapes[1].count == 2);
  CHECK(length_of(two, 1) == doctest::Approx(400));
}

TEST_CASE("geometry: names, and a street in pieces is one line")
{
  using layer_t = writer::layer_t;
  layer_t names{.name = "names"};
  names.add(1, {{{10, 10}}}, {{"name", layer_t::text("Oslo")}, {"population", layer_t::number(700000)}});
  names.add(1, {{{-1, 10}}}, {{"name", layer_t::text("next door")}});
  names.add(1, {{{20, 20}}});
  layer_t roads{.name = "road_names"};
  const auto name = [](const char *text) { return std::vector<std::pair<std::string, writer::bytes_t>>{{"name", layer_t::text(text)}}; };
  roads.add(2, {{{0, 0}, {100, 0}}}, name("Storgata"));
  roads.add(2, {{{200, 0}, {300, 0}}}, name("Storgata"));
  roads.add(2, {{{200, 0}, {100, 0}}}, name("Storgata"));
  roads.add(2, {{{300, 0}, {400, 0}}}, name("Torggata"));
  const auto mesh = build({names, roads});
  REQUIRE(mesh.labels.size() == 3);
  CHECK(mesh.labels[0].text == "Oslo");
  CHECK(mesh.labels[0].population == 700000);
  int found = 0;
  for (const auto &label : mesh.labels)
  {
    if (label.text != "Storgata")
      continue;
    ++found;
    CHECK(label.points.size() == 4);
    CHECK(std::abs(label.points.front().x - label.points.back().x) == 600);
  }
  CHECK(found == 1);
}

TEST_CASE("style: the two looks share their tiles")
{
  CHECK(same_tiles(shortbread_light(), shortbread_dark()));
  auto other = shortbread_light();
  other.language = "name_en";
  CHECK_FALSE(same_tiles(shortbread_light(), other));
  const by_zoom_t width{{{10, 1}, {14, 5}}};
  CHECK(width.at(3) == 1);
  CHECK(width.at(10) == 1);
  CHECK(width.at(14) == 5);
  CHECK(width.at(12) > 1);
  CHECK(width.at(12) < 3); // slower at first
}
