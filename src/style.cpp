#include "tessera/style.h"

#include <algorithm>
#include <cmath>

namespace tessera
{
float by_zoom_t::at(double zoom) const noexcept
{
  if (stops.empty())
    return 0;
  if (zoom <= stops.front().zoom)
    return stops.front().value;
  for (std::size_t i = 1; i < stops.size(); ++i)
  {
    const auto [z0, v0] = stops[i - 1];
    const auto [z1, v1] = stops[i];
    if (zoom >= z1)
      continue;
    constexpr double base = 1.5;
    const double part = (std::pow(base, zoom - z0) - 1) / (std::pow(base, z1 - z0) - 1);
    return float(v0 + (v1 - v0) * part);
  }
  return stops.back().value;
}

bool same_tiles(const style_t &a, const style_t &b)
{
  return a.shapes == b.shapes && a.language == b.language && std::ranges::equal(a.labels, b.labels, {}, &label_style_t::filter, &label_style_t::filter) &&
         std::ranges::equal(a.labels, b.labels, {}, &label_style_t::along, &label_style_t::along);
}

namespace
{
struct palette_t
{
  color_t land, water, built_up, industry, green, wood, farm, sand, ice, site, building, building_edge;
  color_t motorway, trunk, primary, secondary, street, path, rail, casing, motorway_casing;
  color_t boundary;
  color_t text, text_soft, text_road, text_water, halo;
};

struct builder_t
{
  style_t style;

  std::size_t shape(shape_kind_t kind, filter_t filter)
  {
    const shape_t wanted{kind, std::move(filter)};
    const auto it = std::ranges::find(style.shapes, wanted);
    if (it != style.shapes.end())
      return std::size_t(it - style.shapes.begin());
    style.shapes.push_back(wanted);
    return style.shapes.size() - 1;
  }

  void fill(filter_t filter, color_t color, float zoom_from = 0)
  {
    style.layers.push_back({.shape = shape(shape_kind_t::fill, std::move(filter)), .color = color, .width = {}, .zoom_from = zoom_from});
  }

  layer_t &line(filter_t filter, color_t color, by_zoom_t width, float zoom_from = 0)
  {
    return style.layers.emplace_back(layer_t{.shape = shape(shape_kind_t::line, std::move(filter)), .color = color, .width = std::move(width), .zoom_from = zoom_from});
  }
};

struct road_t
{
  std::vector<std::string> kinds;
  color_t color;
  color_t casing;
  by_zoom_t width;
  float zoom_from;
  float casing_from;
};

color_t mix(color_t a, color_t b, float part)
{
  for (std::size_t i = 0; i < 4; ++i)
    a[i] += (b[i] - a[i]) * part;
  return a;
}

style_t shortbread(const palette_t &p)
{
  builder_t b;
  b.style.background = p.land;

  // The ground.
  b.fill({.layer = "land", .kinds = {"residential", "garages", "village_green"}}, p.built_up);
  b.fill({.layer = "land", .kinds = {"commercial", "retail", "industrial", "railway", "landfill", "brownfield", "greenfield", "quarry"}}, p.industry);
  b.fill({.layer = "land", .kinds = {"farmland", "farmyard", "orchard", "vineyard", "allotments", "plant_nursery", "greenhouse_horticulture"}}, p.farm);
  b.fill({.layer = "land", .kinds = {"grass", "grassland", "meadow", "park", "garden", "recreation_ground", "playground", "golf_course", "miniature_golf", "cemetery", "grave_yard", "heath", "scrub"}}, p.green);
  b.fill({.layer = "land", .kinds = {"forest", "wood", "swamp", "bog", "string_bog", "wet_meadow", "marsh"}}, p.wood);
  b.fill({.layer = "land", .kinds = {"beach", "sand", "bare_rock", "scree", "shingle"}}, p.sand);
  b.fill({.layer = "sites", .kinds = {"university", "college", "school", "hospital", "prison", "sports_center", "construction"}}, p.site, 12);

  // Water.
  b.fill({.layer = "ocean"}, p.water);
  b.fill({.layer = "water_polygons", .kinds = {"glacier"}}, p.ice);
  b.fill({.layer = "water_polygons", .kinds = {"water", "river", "canal", "dock", "basin", "reservoir", "swimming_pool"}}, p.water);
  b.line({.layer = "water_lines", .kinds = {"river", "canal"}, .flags = {{"tunnel", false}}}, p.water, {{{9, 1.0f}, {14, 3.0f}, {18, 14.0f}}});
  b.line({.layer = "water_lines", .kinds = {"stream", "ditch"}, .flags = {{"tunnel", false}}}, p.water, {{{12, 0.6f}, {14, 1.2f}, {18, 6.0f}}}, 12);
  b.fill({.layer = "pier_polygons"}, p.land);
  b.line({.layer = "pier_lines"}, p.land, {{{12, 0.8f}, {18, 8.0f}}}, 12);
  b.fill({.layer = "dam_polygons"}, p.site, 12);

  // Roads, from the least to the greatest, so that the greatest are on top where they meet.
  const std::vector<road_t> roads = {
    {{"footway", "steps", "path", "cycleway", "bridleway", "track"}, p.path, p.path, {{{13, 0.6f}, {16, 1.6f}, {18, 4.0f}}}, 13.5f, 99},
    {{"service", "taxiway", "busway", "bus_guideway"}, p.street, p.casing, {{{13, 0.8f}, {15, 2.5f}, {18, 12.0f}}}, 13, 14.5f},
    {{"pedestrian", "living_street"}, p.site, p.casing, {{{12, 0.6f}, {14, 2.5f}, {18, 20.0f}}}, 12, 14},
    {{"residential", "unclassified"}, p.street, p.casing, {{{11, 0.5f}, {14, 4.0f}, {18, 24.0f}}}, 11, 13},
    {{"tertiary", "tertiary_link"}, p.street, p.casing, {{{9, 0.6f}, {14, 6.0f}, {18, 30.0f}}}, 9, 12},
    {{"secondary", "secondary_link"}, p.secondary, p.casing, {{{8, 0.6f}, {14, 7.5f}, {18, 34.0f}}}, 8, 11},
    {{"primary", "primary_link"}, p.primary, p.casing, {{{7, 0.7f}, {14, 9.0f}, {18, 38.0f}}}, 7, 10},
    {{"trunk", "trunk_link"}, p.trunk, p.motorway_casing, {{{5, 0.7f}, {9, 2.0f}, {14, 9.0f}, {18, 38.0f}}}, 5, 9},
    {{"motorway", "motorway_link", "runway"}, p.motorway, p.motorway_casing, {{{5, 0.9f}, {9, 2.5f}, {14, 10.0f}, {18, 40.0f}}}, 5, 9},
  };
  const auto paint = [&](bool tunnel, bool bridge)
  {
    const auto filter = [&](const road_t &road) { return filter_t{.layer = "streets", .kinds = road.kinds, .flags = {{"tunnel", tunnel}, {"bridge", bridge}, {"rail", false}}}; };
    for (const auto &road : roads)
    {
      auto &casing = b.line(filter(road), tunnel ? mix(road.casing, p.land, 0.4f) : road.casing, road.width, road.casing_from);
      casing.edge = bridge ? 1.4f : 0.9f;
      if (tunnel)
      {
        casing.dash = 4;
        casing.gap = 3;
      }
    }
    for (const auto &road : roads)
      b.line(filter(road), tunnel ? mix(road.color, p.land, 0.6f) : road.color, road.width, road.zoom_from);
  };
  const auto rails = [&](bool bridge)
  {
    b.line({.layer = "streets", .kinds = {"rail", "narrow_gauge", "light_rail", "tram", "funicular", "monorail"}, .flags = {{"rail", true}, {"tunnel", false}, {"bridge", bridge}}}, p.rail,
           {{{8, 0.5f}, {14, 1.2f}, {18, 4.0f}}}, 8);
  };
  paint(true, false);
  b.fill({.layer = "street_polygons", .kinds = {"pedestrian", "footway", "service", "runway", "taxiway"}}, p.site, 13);
  paint(false, false);
  rails(false);

  b.fill({.layer = "buildings"}, p.building, 13);
  b.line({.layer = "buildings"}, p.building_edge, {{{15, 0.6f}, {18, 1.2f}}}, 15);
  b.fill({.layer = "bridges"}, p.site, 13);
  paint(false, true);
  rails(true);

  auto &ferry = b.line({.layer = "ferries"}, mix(p.text_water, p.water, 0.4f), {{{8, 0.8f}, {16, 1.6f}}}, 8);
  ferry.dash = 5;
  ferry.gap = 4;
  auto &region = b.line({.layer = "boundaries", .flags = {{"maritime", false}}, .admin_level = 4}, p.boundary, {{{4, 0.6f}, {12, 1.4f}}}, 4);
  region.dash = 4;
  region.gap = 3;
  b.line({.layer = "boundaries", .flags = {{"maritime", false}}, .admin_level = 2}, p.boundary, {{{2, 0.7f}, {6, 1.4f}, {12, 2.6f}}});

  // Names, in the order they are given room.
  const auto label = [&](label_style_t style)
  {
    style.halo = p.halo;
    style.priority = int(b.style.labels.size());
    b.style.labels.push_back(std::move(style));
  };
  label({.filter = {.layer = "boundary_labels", .admin_level = 2}, .size = {{{2, 11}, {6, 18}}}, .color = p.text, .bold = true, .zoom_from = 2, .zoom_to = 8});
  label({.filter = {.layer = "place_labels", .kinds = {"capital"}}, .size = {{{4, 13}, {10, 22}}}, .color = p.text, .bold = true, .zoom_from = 4, .zoom_to = 15});
  label({.filter = {.layer = "place_labels", .kinds = {"state_capital", "city"}}, .size = {{{5, 11.5f}, {12, 20}}}, .color = p.text, .bold = true, .zoom_from = 5, .zoom_to = 15});
  label({.filter = {.layer = "place_labels", .kinds = {"town"}}, .size = {{{7, 11}, {14, 18}}}, .color = p.text, .zoom_from = 7, .zoom_to = 16});
  label({.filter = {.layer = "place_labels", .kinds = {"village", "suburb"}}, .size = {{{10, 11}, {15, 15}}}, .color = p.text, .zoom_from = 10, .zoom_to = 17});
  label({.filter = {.layer = "water_polygons_labels", .kinds = {"water", "river", "glacier", "reservoir"}}, .size = {{{8, 11}, {15, 14}}}, .color = p.text_water, .zoom_from = 8});
  label({.filter = {.layer = "public_transport", .kinds = {"station"}}, .size = {{{13, 11}, {17, 14}}}, .color = p.text_road, .bold = true, .zoom_from = 13});
  label({.filter = {.layer = "street_labels", .kinds = {"motorway", "trunk", "primary", "secondary"}}, .size = {{{12, 10.5f}, {18, 16}}}, .color = p.text_road, .along = true, .zoom_from = 12});
  label({.filter = {.layer = "street_labels", .kinds = {"tertiary", "residential", "unclassified", "living_street", "pedestrian"}},
         .size = {{{14, 10.5f}, {18, 15}}},
         .color = p.text_road,
         .along = true,
         .zoom_from = 14});
  label({.filter = {.layer = "water_lines_labels", .kinds = {"river", "canal"}}, .size = {{{12, 11}, {18, 14}}}, .color = p.text_water, .along = true, .zoom_from = 12});
  label({.filter = {.layer = "place_labels", .kinds = {"quarter", "neighbourhood", "hamlet", "island", "locality"}}, .size = {{{13, 10.5f}, {17, 14}}}, .color = p.text_soft, .zoom_from = 13});
  return std::move(b.style);
}
} // namespace

style_t shortbread_light()
{
  return shortbread({
    .land = rgb(0xf4f2ec),
    .water = rgb(0xa9cfe4),
    .built_up = rgb(0xebe8e1),
    .industry = rgb(0xe6e2df),
    .green = rgb(0xd3e6c0),
    .wood = rgb(0xbcd8ab),
    .farm = rgb(0xf0ecd6),
    .sand = rgb(0xf3e9c6),
    .ice = rgb(0xe9f3f8),
    .site = rgb(0xe9e4ea),
    .building = rgb(0xdad4ca),
    .building_edge = rgb(0xc4bdb1),
    .motorway = rgb(0xf0956a),
    .trunk = rgb(0xf6b27c),
    .primary = rgb(0xfbd38c),
    .secondary = rgb(0xfdeeb2),
    .street = rgb(0xffffff),
    .path = rgb(0xc9b79f),
    .rail = rgb(0x9a979c),
    .casing = rgb(0xcfc8bc),
    .motorway_casing = rgb(0xc9764f),
    .boundary = rgb(0x9b7fa6),
    .text = rgb(0x2c2c34),
    .text_soft = rgb(0x6a6a74),
    .text_road = rgb(0x4a443c),
    .text_water = rgb(0x3b6f8f),
    .halo = rgb(0xffffff, 0.9f),
  });
}

style_t shortbread_dark()
{
  return shortbread({
    .land = rgb(0x1d2026),
    .water = rgb(0x14304a),
    .built_up = rgb(0x23262d),
    .industry = rgb(0x282a30),
    .green = rgb(0x21332a),
    .wood = rgb(0x1c3a2a),
    .farm = rgb(0x26281f),
    .sand = rgb(0x3a3626),
    .ice = rgb(0x36424c),
    .site = rgb(0x2b2c36),
    .building = rgb(0x31343d),
    .building_edge = rgb(0x424651),
    .motorway = rgb(0xb8683f),
    .trunk = rgb(0x9c6641),
    .primary = rgb(0x7e6440),
    .secondary = rgb(0x5f5641),
    .street = rgb(0x434853),
    .path = rgb(0x554d43),
    .rail = rgb(0x666873),
    .casing = rgb(0x15171b),
    .motorway_casing = rgb(0x3f2618),
    .boundary = rgb(0x8c74a0),
    .text = rgb(0xeceef4),
    .text_soft = rgb(0x9ba0ae),
    .text_road = rgb(0xc3c6d0),
    .text_water = rgb(0x7fb2d6),
    .halo = rgb(0x14161a, 0.9f),
  });
}
} // namespace tessera
