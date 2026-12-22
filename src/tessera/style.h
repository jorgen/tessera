#pragma once

#include <array>
#include <cstdint>
#include <string>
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

// Which features of a tile: those of a layer whose `kind` is one of these, whose flags are so (one
// a feature does not have is false), and whose `admin_level` is this.
struct filter_t
{
  std::string layer;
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
  friend bool operator==(const shape_t &, const shape_t &) = default;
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
};

struct style_t
{
  color_t background{};
  std::vector<shape_t> shapes;
  std::vector<layer_t> layers; // drawn in this order
  std::vector<label_style_t> labels;
  // The tag to take a name from before `name`, such as "name_en".
  std::string language;
};

// Two looks for OpenStreetMap's own vector tiles, which follow the Shortbread schema
// (shortbread-tiles.org). They have the same shapes.
[[nodiscard]] style_t shortbread_light();
[[nodiscard]] style_t shortbread_dark();

// Whether tiles cut up for one can be drawn with the other.
[[nodiscard]] bool same_tiles(const style_t &a, const style_t &b);
} // namespace tessera
