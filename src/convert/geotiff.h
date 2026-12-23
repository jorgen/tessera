#pragma once

#include <cstddef>
#include <expected>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace tessera::convert
{
// A grid of heights in a zone of UTM north of the equator.
struct grid_t
{
  int width = 0;
  int height = 0;
  int zone = 0;
  double step = 1; // metres from one height to the next
  // Where the first height is, the north-west one.
  double east = 0;
  double north = 0;
  std::vector<float> heights; // by rows from the north; `none` where there is none
  static constexpr float none = -std::numeric_limits<float>::infinity();
};

// The heights in a GeoTIFF: 32-bit floating point, bare or packed by LZW or deflate. Of the smaller copies
// that such a file may hold too, nothing is read. Not with `heights` false, only where they are.
[[nodiscard]] std::expected<grid_t, std::string> read_geotiff(std::span<const std::byte> bytes, bool heights = true);
} // namespace tessera::convert
