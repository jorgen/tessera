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

struct feature_t
{
  geometry_t type = geometry_t::unknown;
  std::vector<std::uint32_t> tags; // key and value indices, in turn
  std::span<const std::byte> geometry;
};

struct layer_t
{
  std::string_view name;
  std::uint32_t extent = 4096;
  std::vector<std::string_view> keys;
  std::vector<value_t> values;
  std::vector<feature_t> features;

  // The value of `key` on a feature; monostate when it has none.
  [[nodiscard]] value_t find(const feature_t &feature, std::string_view key) const noexcept;
};

[[nodiscard]] std::expected<std::vector<layer_t>, std::string> read(std::span<const std::byte> bytes);

// A feature's parts: every point of a points feature on its own, each line, or each ring of its
// polygons without its first point repeated at the end.
[[nodiscard]] std::expected<std::vector<std::vector<point_t>>, std::string> read_geometry(const feature_t &feature);

// Twice the area a ring goes round; above zero where it is an outer ring, below where it is a hole.
[[nodiscard]] std::int64_t signed_area(std::span<const point_t> ring) noexcept;
} // namespace tessera::mvt
