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
  return a.shapes == b.shapes && a.language == b.language && a.buildings == b.buildings &&
         std::ranges::equal(a.labels, b.labels,
                            [](const label_style_t &one, const label_style_t &other) { return one.filter == other.filter && one.along == other.along && one.field == other.field && one.capitals == other.capitals; });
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

  std::size_t shape(shape_kind_t kind, filter_t filter, float least_area = 0)
  {
    const shape_t wanted{kind, std::move(filter), least_area};
    const auto it = std::ranges::find(style.shapes, wanted);
    if (it != style.shapes.end())
      return std::size_t(it - style.shapes.begin());
    style.shapes.push_back(wanted);
    return style.shapes.size() - 1;
  }

  layer_t &fill(filter_t filter, color_t color, float zoom_from = 0, float least_area = 0)
  {
    return style.layers.emplace_back(layer_t{.shape = shape(shape_kind_t::fill, std::move(filter), least_area), .color = color, .width = {}, .zoom_from = zoom_from, .shift = {}});
  }

  layer_t &line(filter_t filter, color_t color, by_zoom_t width, float zoom_from = 0, float least_area = 0)
  {
    return style.layers.emplace_back(layer_t{.shape = shape(shape_kind_t::line, std::move(filter), least_area), .color = color, .width = std::move(width), .zoom_from = zoom_from, .shift = {}});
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

// Walls and trees are a little darker than the same thing is as a patch of the map: light falls on
// them, and they have to stand out from it.
relief_colors_t relief_of(color_t building, color_t wood, color_t land)
{
  const color_t ink{0, 0, 0, 1};
  const bool dark = land[0] + land[1] + land[2] < 1.5f;
  return {.building = mix(building, {1, 1, 1, 1}, 0.12f), .plant = dark ? mix(wood, {0.45f, 0.6f, 0.5f, 1}, 0.25f) : mix(mix(wood, {0.25f, 0.45f, 0.2f, 1}, 0.4f), ink, 0.05f), .other = mix(land, ink, 0.25f)};
}

style_t shortbread(const palette_t &p)
{
  builder_t b;
  b.style.background = p.land;
  b.style.relief = relief_of(p.building, p.wood, p.land);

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
      if (road.casing_from > 90)
        continue;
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
  label(
    {.filter = {.layer = "street_labels", .kinds = {"tertiary", "residential", "unclassified", "living_street", "pedestrian"}}, .size = {{{14, 10.5f}, {18, 15}}}, .color = p.text_road, .along = true, .zoom_from = 14});
  label({.filter = {.layer = "water_lines_labels", .kinds = {"river", "canal"}}, .size = {{{12, 11}, {18, 14}}}, .color = p.text_water, .along = true, .zoom_from = 12});
  label({.filter = {.layer = "place_labels", .kinds = {"quarter", "neighbourhood", "hamlet", "island", "locality"}}, .size = {{{13, 10.5f}, {17, 14}}}, .color = p.text_soft, .zoom_from = 13});
  return std::move(b.style);
}

// ---- fjord.

struct fjord_palette_t
{
  color_t land, town, works, farm, green, wood, heath, sand, ice, site, paved;
  color_t water, shore, waterline, river;
  color_t building, building_edge, shadow;
  color_t motorway, motorway_edge, main, main_edge, middle, street, edge, path, tunnel, tunnel_edge, rail, tram, pier;
  color_t border, border_band, region, ferry;
  color_t text, text_soft, text_road, text_water, text_green, text_place, halo;
  color_t shield, shield_edge, shield_text, shield_great, shield_great_edge, shield_great_text;
};

style_t fjord(const fjord_palette_t &p)
{
  builder_t b;
  b.style.background = p.land;
  b.style.relief = relief_of(p.building, p.wood, p.land);

  // The ground, all of it close to the paper: what covers most of the picture is what should be
  // noticed least. A few pixels' worth of wood or clearing is only grain, and is left out.
  constexpr float grain = 1024;
  b.fill({.layer = "land", .kinds = {"residential", "garages", "village_green"}}, p.town);
  b.fill({.layer = "land", .kinds = {"commercial", "retail", "industrial", "railway", "landfill", "brownfield", "greenfield", "quarry"}}, p.works);
  b.fill({.layer = "land", .kinds = {"farmland", "farmyard", "orchard", "vineyard", "allotments", "plant_nursery", "greenhouse_horticulture"}}, p.farm, 0, grain);
  b.fill({.layer = "land", .kinds = {"heath", "scrub", "bog", "string_bog", "wet_meadow", "marsh", "swamp"}}, p.heath, 0, grain);
  b.fill({.layer = "land", .kinds = {"forest", "wood"}}, p.wood, 0, 1.5f * grain).fade = 1;
  b.fill({.layer = "land", .kinds = {"beach", "sand", "bare_rock", "scree", "shingle"}}, p.sand);
  b.fill({.layer = "land", .kinds = {"grass", "grassland", "meadow", "park", "garden", "recreation_ground", "playground", "golf_course", "miniature_golf", "cemetery", "grave_yard"}}, p.green, 0, grain);
  b.fill({.layer = "sites", .kinds = {"university", "college", "school", "hospital", "prison", "sports_centre"}}, p.site, 13);

  // A tunnel is a hint of a road: a pale band under everything, the sea too, and a dashed line down its
  // middle that goes on across the water.
  const filter_t streets_below{.layer = "streets", .kinds = {"residential", "unclassified", "tertiary", "secondary", "primary"}, .flags = {{"tunnel", true}, {"rail", false}}};
  const filter_t roads_below{.layer = "streets", .kinds = {"trunk", "motorway"}, .flags = {{"tunnel", true}, {"rail", false}}};
  b.line(streets_below, p.tunnel, {{{13, 2.0f}, {14, 4.0f}, {18, 26.0f}}}, 13).fade = 0.5f;
  b.line(roads_below, p.tunnel, {{{11, 1.6f}, {14, 6.0f}, {18, 34.0f}}}, 11).fade = 0.5f;

  // Water. A river's middle is under the lakes it runs through. The shore is three steps of paler
  // water inside the outline, each opaque, so that segments may overlap.
  b.line({.layer = "water_lines", .kinds = {"river", "canal"}, .flags = {{"tunnel", false}}}, p.river, {{{9, 0.6f}, {12, 1.4f}, {14, 3.0f}, {18, 14.0f}}}, 9).fade = 1;
  b.line({.layer = "water_lines", .kinds = {"stream", "ditch"}, .flags = {{"tunnel", false}}}, p.river, {{{13, 0.6f}, {14, 1.0f}, {18, 5.0f}}}, 13).fade = 1;
  const filter_t sea{.layer = "ocean"};
  const filter_t lakes{.layer = "water_polygons", .kinds = {"water", "river", "canal", "dock", "basin", "reservoir", "swimming_pool"}};
  constexpr float lake = 8192;
  b.fill(sea, p.water);
  b.fill(lakes, p.water, 0, grain);
  b.fill({.layer = "water_polygons", .kinds = {"glacier"}}, p.ice, 0, grain);
  for (const auto &[part, wide] : {std::pair{0.3f, 1.0f}, std::pair{0.62f, 0.58f}, std::pair{1.0f, 0.24f}})
  {
    for (const bool open : {true, false})
    {
      auto &step = b.line(open ? sea : lakes, mix(p.water, p.shore, part), {{{2, 7 * wide}, {8, 13 * wide}, {13, 26 * wide}, {18, 64 * wide}}}, open ? 0.0f : 9.0f, open ? 0 : lake);
      step.form = line_form_t::inside;
      step.soft = 1;
    }
  }
  const by_zoom_t outline{{{2, 0.5f}, {10, 0.8f}, {18, 1.4f}}};
  b.line(sea, p.waterline, outline);
  b.line(lakes, p.waterline, outline, 9, lake).fade = 1;
  b.style.shapes[b.shape(shape_kind_t::line, sea)].shore = true;
  b.style.shapes[b.shape(shape_kind_t::line, lakes, lake)].shore = true;
  for (const auto &[below, from] : {std::pair{streets_below, 13.0f}, std::pair{roads_below, 11.0f}})
  {
    auto &middle = b.line(below, p.tunnel_edge, {{{11, 0.8f}, {14, 1.2f}, {18, 2.5f}}}, from);
    middle.dash = 5;
    middle.gap = 4;
  }
  b.fill({.layer = "pier_polygons"}, p.pier, 12);
  b.line({.layer = "pier_lines"}, p.pier, {{{13, 0.8f}, {18, 8.0f}}}, 13).fade = 1;
  b.fill({.layer = "dam_polygons"}, p.pier, 12);

  // Roads, from the least to the greatest. A slip road is as narrow as it is, not as great as the
  // road it leaves.
  struct fjord_road_t
  {
    std::vector<std::string> kinds;
    std::vector<std::pair<std::string, bool>> flags;
    color_t color, edge;
    by_zoom_t width;
    float zoom_from, edge_from;
  };
  const std::vector<fjord_road_t> roads = {
    {{"footway", "steps", "path", "cycleway", "bridleway", "track"}, {}, p.path, p.edge, {{{14, 0.5f}, {16, 1.2f}, {18, 3.2f}}}, 14.2f, 99},
    {{"service", "busway", "bus_guideway"}, {}, p.street, p.edge, {{{13, 0.5f}, {15, 1.8f}, {18, 10.0f}}}, 13.6f, 15.4f},
    {{"pedestrian", "living_street"}, {}, p.paved, p.edge, {{{13, 0.8f}, {14, 2.2f}, {18, 19.0f}}}, 13, 14.6f},
    {{"residential", "unclassified"}, {}, p.street, p.edge, {{{12, 0.6f}, {14, 3.2f}, {16, 9.0f}, {18, 24.0f}}}, 12, 13.2f},
    {{"primary", "secondary", "tertiary"}, {{"link", true}}, p.middle, p.edge, {{{11, 0.6f}, {14, 3.4f}, {18, 20.0f}}}, 11, 12.5f},
    {{"tertiary"}, {{"link", false}}, p.street, p.edge, {{{10, 0.5f}, {12, 1.7f}, {14, 4.6f}, {18, 29.0f}}}, 10, 12},
    {{"secondary"}, {{"link", false}}, p.middle, p.edge, {{{9, 0.5f}, {12, 2.1f}, {14, 5.6f}, {18, 32.0f}}}, 9, 11},
    {{"motorway", "trunk"}, {{"link", true}}, p.main, p.main_edge, {{{11, 0.6f}, {12, 1.4f}, {14, 4.2f}, {18, 24.0f}}}, 11, 12},
    {{"primary"}, {{"link", false}}, p.main, p.main_edge, {{{8, 0.6f}, {12, 2.6f}, {14, 6.0f}, {18, 35.0f}}}, 8, 10.5f},
    {{"trunk"}, {{"link", false}}, p.motorway, p.motorway_edge, {{{6, 0.7f}, {9, 1.5f}, {12, 3.0f}, {14, 6.6f}, {18, 37.0f}}}, 6, 9},
    {{"motorway"}, {{"link", false}}, p.motorway, p.motorway_edge, {{{5, 0.7f}, {9, 1.8f}, {12, 3.6f}, {14, 7.4f}, {18, 40.0f}}}, 4.3f, 8},
  };
  const auto pave = [&](bool bridge)
  {
    const auto filter = [&](const fjord_road_t &road)
    {
      filter_t out{.layer = "streets", .kinds = road.kinds, .flags = {{"tunnel", false}, {"bridge", bridge}, {"rail", false}}};
      out.flags.insert(out.flags.end(), road.flags.begin(), road.flags.end());
      return out;
    };
    for (const auto &road : roads)
    {
      if (road.edge_from > 90)
        continue;
      auto &edge = b.line(filter(road), road.edge, road.width, road.edge_from);
      edge.edge = bridge ? 1.0f : 0.75f;
      edge.form = line_form_t::joined;
      edge.fade = 0.5f;
    }
    for (const auto &road : roads)
      b.line(filter(road), road.color, road.width, road.zoom_from).fade = 0.7f;
  };
  const auto rails = [&](bool bridge)
  {
    const auto filter = [&](std::vector<std::string> kinds) { return filter_t{.layer = "streets", .kinds = std::move(kinds), .flags = {{"rail", true}, {"tunnel", false}, {"bridge", bridge}}}; };
    b.line(filter({"tram", "monorail", "funicular"}), p.tram, {{{13, 0.6f}, {16, 1.0f}, {18, 2.0f}}}, 13).fade = 1;
    b.line(filter({"rail", "narrow_gauge", "light_rail", "subway"}), p.rail, {{{9, 0.5f}, {13, 0.9f}, {16, 1.6f}, {18, 3.0f}}}, 9).fade = 1;
  };
  b.fill({.layer = "street_polygons", .kinds = {"pedestrian", "footway", "service"}}, p.paved, 14).fade = 0.5f;
  b.line({.layer = "streets", .kinds = {"runway"}}, p.works, {{{10, 1.5f}, {14, 14.0f}, {18, 120.0f}}}, 10);
  b.line({.layer = "streets", .kinds = {"taxiway"}}, p.works, {{{12, 1.0f}, {14, 4.0f}, {18, 40.0f}}}, 12);
  pave(false);
  rails(false);

  // A building stands up from the ground by a shadow, which is itself drawn once more and moved.
  auto &shadow = b.fill({.layer = "buildings"}, p.shadow, 14.2f);
  shadow.shift = {{{14, 0.5f}, {16, 1.6f}, {18, 4.5f}}};
  shadow.fade = 0.8f;
  b.fill({.layer = "buildings"}, p.building, 13.8f).fade = 0.5f;
  b.line({.layer = "buildings"}, p.building_edge, {{{14, 0.5f}, {18, 1.0f}}}, 14.2f).fade = 1;
  b.fill({.layer = "bridges"}, p.pier, 13);
  pave(true);
  rails(true);

  auto &ferry = b.line({.layer = "ferries"}, p.ferry, {{{10, 0.8f}, {16, 1.3f}}}, 10);
  ferry.dash = 4;
  ferry.gap = 4;
  // Borders. A country's has a pale band under it, as in an atlas.
  auto &region = b.line({.layer = "boundaries", .flags = {{"maritime", false}}, .admin_level = 4}, p.region, {{{7, 0.8f}, {12, 1.2f}}}, 7);
  region.dash = 5;
  region.gap = 3;
  const filter_t country{.layer = "boundaries", .flags = {{"maritime", false}}, .admin_level = 2};
  b.line(country, p.border_band, {{{3, 3.0f}, {7, 7.0f}}}, 3).zoom_to = 7.5f;
  b.line(country, p.border, {{{2, 0.6f}, {6, 1.2f}, {12, 2.0f}}});

  // Names, in the order they are given room.
  const auto label = [&](label_style_t style)
  {
    style.halo = p.halo;
    style.priority = int(b.style.labels.size());
    b.style.labels.push_back(std::move(style));
  };
  label({.filter = {.layer = "boundary_labels", .admin_level = 2},
         .size = {{{2, 10}, {4, 13}, {7, 18}}},
         .color = p.text_place,
         .bold = true,
         .zoom_from = 1.5f,
         .zoom_to = 7,
         .capitals = true,
         .spacing = 0.12f,
         .least_size = 28,
         .room = 5,
         .wrap = 9});
  label({.filter = {.layer = "place_labels", .kinds = {"capital"}},
         .size = {{{4, 12.5f}, {8, 17}, {12, 24}}},
         .color = p.text,
         .bold = true,
         .zoom_from = 4,
         .zoom_to = 13.5f,
         .room = 5,
         .dot = {{{4, 5.5f}, {8.9f, 6.5f}, {9, 0}}}});
  label({.filter = {.layer = "place_labels", .kinds = {"state_capital", "city"}},
         .size = {{{5, 11.5f}, {8, 14.5f}, {12, 21}}},
         .color = p.text,
         .bold = true,
         .zoom_from = 4.6f,
         .zoom_to = 13.5f,
         .room = 6,
         .dot = {{{5, 4}, {8.9f, 5}, {9, 0}}}});
  label(
    {.filter = {.layer = "place_labels", .kinds = {"town"}}, .size = {{{7, 11.5f}, {10, 13.5f}, {14, 18}}}, .color = p.text, .zoom_from = 7, .zoom_to = 15, .room = 8, .wrap = 9, .dot = {{{7, 3}, {8.9f, 3.5f}, {9, 0}}}});
  label({.filter = {.layer = "street_labels", .kinds = {"motorway", "trunk"}},
         .size = {{{10, 9.5f}, {16, 11.5f}}},
         .color = p.shield_great_text,
         .bold = true,
         .along = true,
         .zoom_from = 10,
         .field = "ref",
         .room = 14,
         .plate = p.shield_great,
         .plate_edge = p.shield_great_edge});
  label({.filter = {.layer = "place_labels", .kinds = {"village"}}, .size = {{{10, 11.5f}, {15, 16}}}, .color = p.text, .zoom_from = 10, .zoom_to = 16, .room = 6, .wrap = 9});
  label({.filter = {.layer = "place_labels", .kinds = {"suburb"}},
         .size = {{{11, 10}, {15, 13.5f}}},
         .color = p.text_place,
         .bold = true,
         .zoom_from = 11,
         .zoom_to = 15.6f,
         .capitals = true,
         .spacing = 0.09f,
         .room = 10,
         .wrap = 9});
  label({.filter = {.layer = "water_polygons_labels", .kinds = {"water", "river", "reservoir"}},
         .size = {{{6, 11}, {15, 14.5f}}},
         .color = p.text_water,
         .zoom_from = 6,
         .italic = true,
         .spacing = 0.03f,
         .least_size = 46,
         .room = 6,
         .wrap = 7});
  label({.filter = {.layer = "public_transport", .kinds = {"station"}}, .size = {{{14, 11.5f}, {17, 14}}}, .color = p.text_road, .bold = true, .zoom_from = 14, .wrap = 8, .dot = {{{14, 5}, {17, 7}}}});
  label({.filter = {.layer = "street_labels", .kinds = {"primary", "secondary"}},
         .size = {{{12, 9}, {16, 11}}},
         .color = p.shield_text,
         .bold = true,
         .along = true,
         .zoom_from = 12.5f,
         .field = "ref",
         .room = 18,
         .plate = p.shield,
         .plate_edge = p.shield_edge});
  label({.filter = {.layer = "street_labels", .kinds = {"motorway", "trunk", "primary", "secondary"}}, .size = {{{13, 11}, {18, 16}}}, .color = p.text_road, .along = true, .zoom_from = 13, .spacing = 0.02f});
  label({.filter = {.layer = "street_labels", .kinds = {"tertiary", "residential", "unclassified", "living_street", "pedestrian"}},
         .size = {{{14, 10.5f}, {18, 15}}},
         .color = p.text_road,
         .along = true,
         .zoom_from = 14.3f,
         .spacing = 0.02f});
  label({.filter = {.layer = "water_lines_labels", .kinds = {"river", "canal"}}, .size = {{{12, 11}, {18, 14}}}, .color = p.text_water, .along = true, .zoom_from = 12, .italic = true, .spacing = 0.05f});
  label({.filter = {.layer = "pois", .key = "leisure", .kinds = {"park"}}, .size = {{{15, 11}, {18, 14}}}, .color = p.text_green, .zoom_from = 15, .italic = true, .room = 6, .wrap = 7});
  label({.filter = {.layer = "place_labels", .kinds = {"quarter", "neighbourhood", "hamlet", "island"}}, .size = {{{13, 10.5f}, {17, 14}}}, .color = p.text_soft, .zoom_from = 13, .room = 8, .wrap = 8});
  label({.filter = {.layer = "pois", .key = "tourism", .kinds = {"museum", "attraction", "gallery", "zoo"}},
         .size = {{{16, 11}, {18, 13}}},
         .color = p.text_place,
         .zoom_from = 16,
         .room = 6,
         .wrap = 7,
         .dot = {{{16, 4}, {18, 5}}}});
  label({.filter = {.layer = "pois", .key = "amenity", .kinds = {"theatre", "library", "townhall", "university", "hospital", "place_of_worship", "arts_centre"}},
         .size = {{{16, 10.5f}, {18, 13}}},
         .color = p.text_place,
         .zoom_from = 16.3f,
         .room = 8,
         .wrap = 7,
         .dot = {{{16, 4}, {18, 5}}}});
  label({.filter = {.layer = "addresses", .key = "housenumber"}, .size = {{{17, 9.5f}, {19, 12}}}, .color = p.text_soft, .zoom_from = 17, .field = "housenumber", .room = 5});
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

style_t fjord_light()
{
  return fjord({
    .land = rgb(0xf5f2ea),
    .town = rgb(0xf0ece4),
    .works = rgb(0xe8e4dc),
    .farm = rgb(0xf3eedb),
    .green = rgb(0xdde8cb),
    .wood = rgb(0xd3e0c4),
    .heath = rgb(0xe6e8d3),
    .sand = rgb(0xf2e8cd),
    .ice = rgb(0xf0f6f8),
    .site = rgb(0xefe6dd),
    .paved = rgb(0xf8f5ef),
    .water = rgb(0x9dc4d6),
    .shore = rgb(0xbfdbe4),
    .waterline = rgb(0x7fa9bc),
    .river = rgb(0x94bccf),
    .building = rgb(0xe2d8ca),
    .building_edge = rgb(0xc9bdac),
    .shadow = rgb(0x4a4658, 0.30f),
    .motorway = rgb(0xf2bd78),
    .motorway_edge = rgb(0xcf9b5a),
    .main = rgb(0xf9dca5),
    .main_edge = rgb(0xd6b67e),
    .middle = rgb(0xfdf0cc),
    .street = rgb(0xffffff),
    .edge = rgb(0xd0c8ba),
    .path = rgb(0xd6cab8),
    .tunnel = rgb(0xf1e7d5),
    .tunnel_edge = rgb(0xcdb796),
    .rail = rgb(0xb6b2b2),
    .tram = rgb(0xb9b4b2),
    .pier = rgb(0xf1ede4),
    .border = rgb(0x8d8298),
    .border_band = rgb(0xe4dde3),
    .region = rgb(0xb0a6b6),
    .ferry = rgb(0x6f9db4),
    .text = rgb(0x26313d),
    .text_soft = rgb(0x75746f),
    .text_road = rgb(0x50504e),
    .text_water = rgb(0x35697f),
    .text_green = rgb(0x4f7347),
    .text_place = rgb(0x5d6470),
    .halo = rgb(0xfbf9f4, 0.88f),
    .shield = rgb(0xffffff),
    .shield_edge = rgb(0xb4aa99),
    .shield_text = rgb(0x4e4a43),
    .shield_great = rgb(0x4d7c66),
    .shield_great_edge = rgb(0xf5f2ea),
    .shield_great_text = rgb(0xffffff),
  });
}

style_t fjord_dark()
{
  return fjord({
    .land = rgb(0x23282f),
    .town = rgb(0x282d35),
    .works = rgb(0x2c3038),
    .farm = rgb(0x282c2e),
    .green = rgb(0x26342f),
    .wood = rgb(0x233029),
    .heath = rgb(0x283130),
    .sand = rgb(0x35342f),
    .ice = rgb(0x3b4751),
    .site = rgb(0x2e303a),
    .paved = rgb(0x323842),
    .water = rgb(0x131f2b),
    .shore = rgb(0x1d3040),
    .waterline = rgb(0x2d4655),
    .river = rgb(0x1a2e3d),
    .building = rgb(0x343b46),
    .building_edge = rgb(0x444c59),
    .shadow = rgb(0x0b0e12, 0.45f),
    .motorway = rgb(0xaa804b),
    .motorway_edge = rgb(0x1b1c1f),
    .main = rgb(0x80694a),
    .main_edge = rgb(0x1b1c1f),
    .middle = rgb(0x5b5850),
    .street = rgb(0x454c58),
    .edge = rgb(0x1c2026),
    .path = rgb(0x3f4650),
    .tunnel = rgb(0x2c313a),
    .tunnel_edge = rgb(0x444a54),
    .rail = rgb(0x5b626e),
    .tram = rgb(0x565c67),
    .pier = rgb(0x2b313a),
    .border = rgb(0x9087a3),
    .border_band = rgb(0x2f3240),
    .region = rgb(0x5f5b70),
    .ferry = rgb(0x44677c),
    .text = rgb(0xeff1f4),
    .text_soft = rgb(0x8f97a3),
    .text_road = rgb(0xb9bfc8),
    .text_water = rgb(0x7ba9c2),
    .text_green = rgb(0x86ab86),
    .text_place = rgb(0xa5adba),
    .halo = rgb(0x1b2026, 0.88f),
    .shield = rgb(0x3a404a),
    .shield_edge = rgb(0x6a7280),
    .shield_text = rgb(0xd5d9e0),
    .shield_great = rgb(0x3f6b57),
    .shield_great_edge = rgb(0x1b2026),
    .shield_great_text = rgb(0xf0f4f1),
  });
}

std::span<const named_style_t> styles() noexcept
{
  static constexpr named_style_t all[] = {{"fjord-light", fjord_light}, {"fjord-dark", fjord_dark}, {"shortbread-light", shortbread_light}, {"shortbread-dark", shortbread_dark}};
  return all;
}
} // namespace tessera
