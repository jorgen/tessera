#include "convert/coverage.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace tessera::convert
{
namespace
{
constexpr int all_known = cells_t::pixels * cells_t::pixels;

std::int64_t cell_at(double metres, double side)
{
  return std::int64_t(std::floor(metres / side + 1e-9));
}
} // namespace

cells_t cells_of(const grid_t &grid)
{
  cells_t out;
  out.side = grid.step * cells_t::pixels;
  const double south = grid.north - (grid.height - 1) * grid.step;
  const double right = grid.east + (grid.width - 1) * grid.step;
  out.left = cell_at(grid.east, out.side);
  out.bottom = cell_at(south, out.side);
  out.wide = int(cell_at(right, out.side) - out.left) + 1;
  out.high = int(cell_at(grid.north, out.side) - out.bottom) + 1;
  out.known.resize(std::size_t(out.wide) * std::size_t(out.high));
  out.holes.resize(out.known.size());
  std::vector<std::size_t> columns(std::size_t(grid.width));
  for (int x = 0; x < grid.width; ++x)
    columns[std::size_t(x)] = std::size_t(cell_at(grid.east + x * grid.step, out.side) - out.left);
  for (int y = 0; y < grid.height; ++y)
  {
    const auto row = std::size_t(cell_at(grid.north - y * grid.step, out.side) - out.bottom) * std::size_t(out.wide);
    const auto *heights = &grid.heights[std::size_t(y) * std::size_t(grid.width)];
    for (std::size_t x = 0; x < columns.size(); ++x)
    {
      if (heights[x] == grid_t::none)
        out.holes[row + columns[x]] = true;
      else
        ++out.known[row + columns[x]];
    }
  }
  return out;
}

coverage_t::coverage_t(const std::vector<cells_t> &parts, double over)
  : _over(std::max(over, 1.0))
{
  if (parts.empty())
    return;
  _side = parts.front().side;
  _left = _bottom = std::numeric_limits<std::int64_t>::max();
  std::int64_t right = std::numeric_limits<std::int64_t>::min();
  std::int64_t top = right;
  for (const auto &part : parts)
  {
    _left = std::min(_left, part.left);
    _bottom = std::min(_bottom, part.bottom);
    right = std::max(right, part.left + part.wide);
    top = std::max(top, part.bottom + part.high);
  }
  _wide = int(right - _left);
  _high = int(top - _bottom);
  const auto across = std::size_t(_wide);
  std::vector<std::uint16_t> known(across * std::size_t(_high));
  std::vector<bool> holes(known.size());
  for (const auto &part : parts)
  {
    for (int y = 0; y < part.high; ++y)
    {
      for (int x = 0; x < part.wide; ++x)
      {
        const auto from = std::size_t(y) * std::size_t(part.wide) + std::size_t(x);
        const auto to = std::size_t(part.bottom - _bottom + y) * across + std::size_t(part.left - _left + x);
        // One that has all of it says so for good.
        if (part.known[from] == all_known)
          known[to] = std::numeric_limits<std::uint16_t>::max();
        else if (known[to] != std::numeric_limits<std::uint16_t>::max())
          known[to] = std::uint16_t(std::min(known[to] + part.known[from], 60000));
        if (part.holes[from])
          holes[to] = true;
      }
    }
  }
  constexpr float endless = 1e9f;
  _distances.resize(known.size());
  for (std::size_t i = 0; i < known.size(); ++i)
  {
    const bool whole = known[i] == std::numeric_limits<std::uint16_t>::max() || (known[i] >= all_known && !holes[i]);
    _distances[i] = whole ? endless : 0.0f;
  }
  // There and back over all of them; outside there is nothing.
  constexpr float corner = 1.41421356f;
  const auto step = [&](std::int64_t x, std::int64_t y, int way)
  {
    auto &here = _distances[std::size_t(y) * across + std::size_t(x)];
    if (here == 0)
      return;
    here = std::min({here, distance(x - way, y) + 1, distance(x, y - way) + 1, distance(x - way, y - way) + corner, distance(x + way, y - way) + corner,
                     std::min({float(x), float(y), float(_wide - 1 - x), float(_high - 1 - y)}) + 1});
  };
  for (std::int64_t y = 0; y < _high; ++y)
  {
    for (std::int64_t x = 0; x < _wide; ++x)
      step(x, y, 1);
  }
  for (std::int64_t y = _high - 1; y >= 0; --y)
  {
    for (std::int64_t x = _wide - 1; x >= 0; --x)
      step(x, y, -1);
  }
}

float coverage_t::distance(std::int64_t x, std::int64_t y) const noexcept
{
  return x < 0 || y < 0 || x >= _wide || y >= _high ? 0.0f : _distances[std::size_t(y) * std::size_t(_wide) + std::size_t(x)];
}

double coverage_t::weight(utm_t place) const noexcept
{
  const double x = place.east / _side - double(_left) - 0.5;
  const double y = place.north / _side - double(_bottom) - 0.5;
  const auto x0 = std::int64_t(std::floor(x));
  const auto y0 = std::int64_t(std::floor(y));
  const double px = x - double(x0);
  const double py = y - double(y0);
  const double cells = (distance(x0, y0) * (1 - px) + distance(x0 + 1, y0) * px) * (1 - py) + (distance(x0, y0 + 1) * (1 - px) + distance(x0 + 1, y0 + 1) * px) * py;
  // A cell and a half from the middle of one that is not whole there are heights all round for sure.
  const double t = std::clamp((cells - 1.5) * _side / _over, 0.0, 1.0);
  return t * t * (3 - 2 * t);
}

coverage_t::box_t coverage_t::box() const noexcept
{
  return {{double(_left) * _side, double(_bottom) * _side}, {double(_left + _wide) * _side, double(_bottom + _high) * _side}};
}
} // namespace tessera::convert
