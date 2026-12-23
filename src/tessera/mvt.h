#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Mapbox vector tiles, version 2 of the format: a protocol buffer of layers of features. What is
// read points into the bytes it was read from.
namespace tessera::mvt
{
enum class geometry_t : std::uint8_t
{
  unknown,
  points,
  lines,
  polygons,
};

using value_t = std::variant<std::monostate, std::string_view, double, bool>;

struct point_t
{
  std::int32_t x = 0;
  std::int32_t y = 0;
  friend bool operator==(const point_t &, const point_t &) = default;
};

// Lists of points, end to end in one: a tile has some hundred thousand short ones.
struct parts_t
{
  std::vector<point_t> points;
  std::vector<std::uint32_t> ends; // where in `points` each part stops

  [[nodiscard]] std::size_t size() const noexcept
  {
    return ends.size();
  }
  [[nodiscard]] std::size_t start(std::size_t part) const noexcept
  {
    return part == 0 ? 0 : ends[part - 1];
  }
  [[nodiscard]] std::span<const point_t> operator[](std::size_t part) const noexcept
  {
    return std::span(points).subspan(start(part), ends[part] - start(part));
  }
  // Leave only the first so many.
  void keep(std::size_t parts) noexcept
  {
    points.resize(start(parts));
    ends.resize(parts);
  }
};

struct feature_t
{
  geometry_t type = geometry_t::unknown;
  // Where its tags are in the layer's: key and value indices, in turn.
  std::uint32_t first_tag = 0;
  std::uint32_t tag_count = 0;
  std::span<const std::byte> geometry;
};

struct layer_t
{
  std::string_view name;
  std::uint32_t extent = 4096;
  std::vector<std::string_view> keys;
  std::vector<value_t> values;
  std::vector<feature_t> features;
  std::vector<std::uint32_t> tags; // of all its features

  [[nodiscard]] std::span<const std::uint32_t> tags_of(const feature_t &feature) const noexcept
  {
    return std::span(tags).subspan(feature.first_tag, feature.tag_count);
  }
  // The value of `key` on a feature; monostate when it has none.
  [[nodiscard]] value_t find(const feature_t &feature, std::string_view key) const noexcept;
};

[[nodiscard]] std::expected<std::vector<layer_t>, std::string> read(std::span<const std::byte> bytes);

// A feature's parts: every point of a points feature on its own, each line, or each ring of its
// polygons without its first point repeated at the end. They replace what is in `parts`.
[[nodiscard]] std::expected<void, std::string> read_geometry(const feature_t &feature, parts_t &parts);

// Twice the area a ring goes round; above zero where it is an outer ring, below where it is a hole.
[[nodiscard]] std::int64_t signed_area(std::span<const point_t> ring) noexcept;
} // namespace tessera::mvt
