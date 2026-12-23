#pragma once

#include <cstdint>
#include <vector>

#include "convert/geotiff.h"
#include "tessera/utm.h"

namespace tessera::convert
{
// Where there are heights, in cells of some pixels each way: of one grid, or of many.
struct cells_t
{
  static constexpr int pixels = 20;
  double side = 0; // of a cell, metres
  // The first cell, counted from 0 metres east and north.
  std::int64_t left = 0;
  std::int64_t bottom = 0;
  int wide = 0;
  int high = 0;
  std::vector<std::uint16_t> known; // how many heights each has
  std::vector<bool> holes;          // whether one is missing in it
};
[[nodiscard]] cells_t cells_of(const grid_t &grid);

// How much the heights count at a place: nothing where they end, and all of it from some way inside.
class coverage_t
{
public:
  // `over` is that way, metres. A cell that several grids share is whole if one of them has all of it, or
  // if together they do.
  coverage_t(const std::vector<cells_t> &parts, double over);
  [[nodiscard]] double weight(utm_t place) const noexcept;

  struct box_t
  {
    utm_t low;
    utm_t high;
  };
  [[nodiscard]] box_t box() const noexcept;

private:
  [[nodiscard]] float distance(std::int64_t x, std::int64_t y) const noexcept;
  double _side = 1;
  double _over;
  std::int64_t _left = 0;
  std::int64_t _bottom = 0;
  int _wide = 0;
  int _high = 0;
  std::vector<float> _distances; // in cells, to the nearest that is not whole
};
} // namespace tessera::convert
