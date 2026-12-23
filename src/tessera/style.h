#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What a map looks like, as data. A style has shapes, which say which features become geometry, and
// layers, which say how a shape is painted. A tile is cut up by shape once, when it is loaded; the
// layers are only read when it is drawn, so another colour, width or theme costs no tile anything.
namespace tessera
{
using color_t = std::array<float, 4>; // sRGB, straight alpha

constexpr color_t rgb(std::uint32_t hex, float alpha = 1) noexcept
{
  return {float((hex >> 16) & 0xff) / 255, float((hex >> 8) & 0xff) / 255, float(hex & 0xff) / 255, alpha};
}

// A number that goes with the zoom: `stops` are zooms and values, and between two it grows as the
// map does, by a factor for each level.
struct by_zoom_t
{
  struct stop_t
  {
    float zoom = 0;
    float value = 0;
    friend bool operator==(const stop_t &, const stop_t &) = default;
  };
  std::vector<stop_t> stops;

  [[nodiscard]] float at(double zoom) const noexcept;
  friend bool operator==(const by_zoom_t &, const by_zoom_t &) = default;
};

// Which features of a tile: those of a layer whose `key` is one of these kinds, whose flags are so
// (one a feature does not have is false), and whose `admin_level` is this.
struct filter_t
{
  std::string layer;
  std::string key = "kind";
  std::vector<std::string> kinds; // empty for any
  std::vector<std::pair<std::string, bool>> flags;
  int admin_level = 0; // 0 for any
  friend bool operator==(const filter_t &, const filter_t &) = default;
};

enum class shape_kind_t : std::uint8_t
{
  fill,
  line, // of a polygon too, its outline
};

struct shape_t
{
  shape_kind_t kind = shape_kind_t::fill;
  filter_t filter;
  // Rings of a polygon with less area than this are left out, in square units of a tile: a pixel is
  // 256 of them where a tile is as large as it is meant to be shown. A country's ponds and the
  // clearings in its woods are most of a tile's bytes, and too small to see.
  float least_area = 0;
  // For an outline drawn with line_form_t::inside: it is measured how far each part of it is from the
  // other shore, and the line stops short of that, so that it does not cross a river to its far bank.
  // Its dashes have no length to go by then.
  bool shore = false;
  friend bool operator==(const shape_t &, const shape_t &) = default;
};

// How a line ends, and which side of it there is (gpu::constants_t::form).
enum class line_form_t : std::uint8_t
{
  round,
  joined, // round only at bends: the edge of a road, which should not go across the next one
  inside, // of a polygon's outline, only the half that is in the polygon
};

struct layer_t
{
  std::size_t shape = 0;
  color_t color{};
  // For a line, in logical pixels. `edge` is added on each side: the casing of a road.
  by_zoom_t width;
  float edge = 0;
  float dash = 0;
  float gap = 0;
  float zoom_from = 0;
  float zoom_to = 99;
  // It comes in over this many levels from `zoom_from`.
  float fade = 0;
  line_form_t form = line_form_t::round;
  float soft = 0; // how many logical pixels its edges fade over
  // Moved right and down on the picture, whichever way the map is turned, in logical pixels: a
  // building's shadow.
  by_zoom_t shift;
};

struct label_style_t
{
  filter_t filter;
  by_zoom_t size; // logical pixels
  color_t color{};
  color_t halo{};
  bool bold = false;
  // Along the line rather than at a point.
  bool along = false;
  // Lower goes first where two do not fit; within one, the feature with the most `population`.
  int priority = 0;
  float zoom_from = 0;
  float zoom_to = 99;
  // The tag that is written, where it is not the name: "ref" for a road's number.
  std::string field;
  bool italic = false;
  bool capitals = false;
  float spacing = 0; // between letters, in ems; not in scripts whose letters join
  // Shown when what it names is this many logical pixels across, going by its `way_area`; so a map
  // of a country names its lakes and not its ponds.
  float least_size = 0;
  float room = 3; // kept free around it, logical pixels
  // Broken into lines longer than this many ems, where there are spaces. 0 for never.
  float wrap = 0;
  // A plate behind it, a road's shield: an `along` name is then upright on its road. None if clear.
  color_t plate{};
  color_t plate_edge{};
  // A dot on the place, this large, with the name above it.
  by_zoom_t dot;
};

// What stands up from the ground of a map with heights.
struct relief_colors_t
{
  color_t building{};
  color_t plant{};
  color_t other{};
  friend bool operator==(const relief_colors_t &, const relief_colors_t &) = default;
};

struct style_t
{
  color_t background{};
  std::vector<shape_t> shapes;
  std::vector<layer_t> layers; // drawn in this order
  std::vector<label_style_t> labels;
  // The tag to take a name from before `name`, such as "name_en".
  std::string language;
  // The tiles' layer whose polygons are buildings.
  std::string buildings = "buildings";
  relief_colors_t relief;
};

// Looks for OpenStreetMap's own vector tiles, which follow the Shortbread schema
// (shortbread-tiles.org). The light and the dark one of a pair have the same shapes.
//
// fjord is the one to use: quiet ground, water that is paler along the shore, roads told apart by
// width before colour. shortbread is a plain map in the usual colours.
[[nodiscard]] style_t fjord_light();
[[nodiscard]] style_t fjord_dark();
[[nodiscard]] style_t shortbread_light();
[[nodiscard]] style_t shortbread_dark();

// All of them by name, "fjord-light" first.
struct named_style_t
{
  std::string_view name;
  style_t (*make)();
};
[[nodiscard]] std::span<const named_style_t> styles() noexcept;

// Whether tiles cut up for one can be drawn with the other.
[[nodiscard]] bool same_tiles(const style_t &a, const style_t &b);
} // namespace tessera
