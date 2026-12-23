#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>
#include <string_view>

#include "../src/shore.h"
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

TEST_CASE("geometry: what is too small is left out, and the tile's side is no shore")
{
  style_t style;
  style.shapes = {{.kind = shape_kind_t::fill, .filter = {.layer = "water"}, .least_area = 1000}, {.kind = shape_kind_t::line, .filter = {.layer = "water"}, .least_area = 1000, .shore = true}};
  writer::layer_t water{.name = "water", .extent = tile_units};
  // The west of the tile up to a straight shore, with an island 40 across and one of 10; then a pond.
  water.add(3, {{{0, 0}, {1000, 0}, {1000, 8192}, {0, 8192}}, {{500, 500}, {500, 540}, {540, 540}, {540, 500}}, {{100, 100}, {100, 110}, {110, 110}, {110, 100}}});
  water.add(3, {{{5000, 5000}, {5020, 5000}, {5020, 5020}, {5000, 5020}}});
  std::vector<std::byte> tile;
  water.write(tile);
  const auto mesh = build_tile(tile, style);
  REQUIRE(mesh);
  CHECK(mesh->vertices.size() >= 8);
  CHECK(std::ranges::none_of(mesh->vertices, [](const auto &v) { return v.x == 110 || v.x == 5000; }));
  // One side of the sea and four of the island.
  REQUIRE(mesh->segments.size() == 5);
  CHECK(mesh->segments[0].x0 == 1000);
  CHECK(mesh->segments[0].x1 == 1000);
}

TEST_CASE("geometry: a shore line stops short of the far bank and rounds only headlands")
{
  // A canal 40 wide, and a square lake with room, both the right way round.
  std::vector<gpu::line_segment_t> segments = {{0, 100, 400, 100, 0}, {400, 100, 400, 140, 0}, {400, 140, 0, 140, 0}, {0, 140, 0, 100, 0}, {2000, 2000, 4000, 2000, 0}, {4000, 2000, 4000, 4000, 0}, {4000, 4000, 2000, 4000, 0}, {2000, 4000, 2000, 2000, 0}};
  auto turned = segments;
  measure_shores(segments);
  CHECK(segments[0].along == doctest::Approx(24));
  CHECK(segments[2].along == doctest::Approx(24));
  CHECK(segments[4].along == doctest::Approx(shore_most * 0.6f));
  // The same square as an island: every corner is a headland, and both ends of each side are round.
  std::ranges::reverse(turned);
  for (auto &s : turned)
  {
    std::swap(s.x0, s.x1);
    std::swap(s.y0, s.y1);
  }
  measure_shores(turned);
  CHECK(turned[0].along == doctest::Approx(shore_most * 0.6f + 6 * shore_most));
}

TEST_CASE("geometry: names in capitals, and numbers in their place")
{
  style_t style;
  style.labels = {{.filter = {.layer = "places"}, .capitals = true}, {.filter = {.layer = "roads"}, .along = true, .field = "ref"}};
  const auto tags = [](const char *key, const char *text) { return std::vector<std::pair<std::string, writer::bytes_t>>{{key, writer::layer_t::text(text)}}; };
  writer::layer_t places{.name = "places"};
  for (const char *name : {"Tromsø vest", "Ελλάς", "Қазақстан", "België", "straße ÿ", "東京"})
    places.add(1, {{{10, 10}}}, tags("name", name));
  writer::layer_t roads{.name = "roads"};
  roads.add(2, {{{0, 0}, {100, 0}}}, tags("ref", "E 6\nE 18"));
  roads.add(2, {{{0, 9}, {100, 9}}}, tags("name", "Storgata"));
  std::vector<std::byte> tile;
  places.write(tile);
  roads.write(tile);
  const auto mesh = build_tile(tile, style);
  REQUIRE(mesh);
  std::vector<std::string> texts;
  for (const auto &label : mesh->labels)
    texts.push_back(label.text);
  CHECK(texts == std::vector<std::string>{"TROMSØ VEST", "ΕΛΛΆΣ", "ҚАЗАҚСТАН", "BELGIË", "STRAßE Ÿ", "東京", "E 6"});
}

TEST_CASE("style: every look can be named, and refers to nothing it does not have")
{
  REQUIRE(styles().size() >= 4);
  std::set<std::string_view> names;
  for (const auto &[name, make] : styles())
  {
    CAPTURE(name);
    CHECK(names.insert(name).second);
    const auto style = make();
    CHECK(style.background[3] == 1);
    std::vector<bool> painted(style.shapes.size());
    for (const auto &layer : style.layers)
    {
      REQUIRE(layer.shape < style.shapes.size());
      painted[layer.shape] = true;
      CHECK(layer.color[3] > 0);
      CHECK(layer.zoom_from < layer.zoom_to);
      if (style.shapes[layer.shape].kind == shape_kind_t::line)
        CHECK(layer.width.at(layer.zoom_from + 1) > 0);
      // What a shore measures is where dashes would be counted from.
      CHECK((layer.form == line_form_t::inside) <= style.shapes[layer.shape].shore);
      CHECK((layer.dash > 0) <= !style.shapes[layer.shape].shore);
    }
    // One that nothing paints is memory in every tile for nothing.
    CHECK(std::ranges::count(painted, false) == 0);
    for (const auto &label : style.labels)
      CHECK(label.size.at(label.zoom_from) > 5);
  }
}

TEST_CASE("style: the light and the dark one of a look share their tiles")
{
  CHECK(same_tiles(fjord_light(), fjord_dark()));
  CHECK_FALSE(same_tiles(fjord_light(), shortbread_light()));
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
