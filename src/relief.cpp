#include "tessera/relief.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <unordered_map>

#include <mapbox/earcut.hpp>

#include "roof.h"

namespace mapbox::util
{
template <>
struct nth<0, tessera::gpu::fill_vertex_t>
{
  static auto get(const tessera::gpu::fill_vertex_t &p)
  {
    return p.x;
  }
};
template <>
struct nth<1, tessera::gpu::fill_vertex_t>
{
  static auto get(const tessera::gpu::fill_vertex_t &p)
  {
    return p.y;
  }
};
} // namespace mapbox::util

namespace tessera
{
namespace
{
constexpr int cell_units = tile_units / relief_t::cells;
// The grid that is worked on has a row more on each side, for which way the ground faces at them.
constexpr int wide = land_t::wide;

struct cell_t
{
  float sum = 0;
  float weight = 0;
};

// What a grid of values has no value for, from further and further around.
void fill_gaps(std::vector<cell_t> &grid, int width)
{
  if (width <= 1)
    return;
  const int half = (width + 1) / 2;
  std::vector<cell_t> coarse(std::size_t(half) * std::size_t(half));
  for (int y = 0; y < width; ++y)
  {
    for (int x = 0; x < width; ++x)
    {
      const auto &from = grid[std::size_t(y * width + x)];
      // However many points one place had, it counts once: a tree's trunk is no more of the ground.
      const float weight = std::min(from.weight, 1.0f);
      auto &to = coarse[std::size_t(y / 2 * half + x / 2)];
      if (weight > 0)
      {
        to.sum += from.sum / from.weight * weight;
        to.weight += weight;
      }
    }
  }
  fill_gaps(coarse, half);
  const auto value = [&](int x, int y)
  {
    const auto &c = coarse[std::size_t(std::clamp(y, 0, half - 1) * half + std::clamp(x, 0, half - 1))];
    return c.weight > 0 ? c.sum / c.weight : 0.0f;
  };
  for (int y = 0; y < width; ++y)
  {
    for (int x = 0; x < width; ++x)
    {
      auto &to = grid[std::size_t(y * width + x)];
      if (to.weight >= 1)
        continue;
      // Between the middles of the four nearest.
      const float fx = float(x) * 0.5f - 0.25f;
      const float fy = float(y) * 0.5f - 0.25f;
      const int left = int(std::floor(fx));
      const int top = int(std::floor(fy));
      const float px = fx - float(left);
      const float py = fy - float(top);
      const float around = (value(left, top) * (1 - px) + value(left + 1, top) * px) * (1 - py) + (value(left, top + 1) * (1 - px) + value(left + 1, top + 1) * px) * py;
      to.sum += around * (1 - to.weight);
      to.weight = 1;
    }
  }
}

double tile_metres(tile_id_t tile)
{
  const double y = (tile.y + 0.5) * std::exp2(-tile.z);
  return 40075016.686 * std::exp2(-tile.z) / std::cosh((0.5 - y) * 2 * std::numbers::pi);
}

std::uint8_t to_byte(float facing)
{
  return std::uint8_t(std::clamp(std::lround(facing * 127) + 128L, 1L, 255L));
}

std::array<std::uint8_t, 4> facing(float x, float y, float z, float bright = 1)
{
  const float length = std::sqrt(x * x + y * y + z * z);
  return {to_byte(x / length), to_byte(y / length), to_byte(z / length), std::uint8_t(std::lround(std::clamp(bright, 0.0f, 1.0f) * 255))};
}

std::int16_t to_unit(float v)
{
  return std::int16_t(std::clamp(std::lround(v), -32768L, 32767L));
}

// What stands on the ground is drawn from where the survey counts for this much. Nearer its end the real
// ground cannot be told from the one that is drawn, and a tree would be a tower.
constexpr float edge_least = 0.3f;

// 0 at the end of what was surveyed and 1 from some way inside.
struct edge_t
{
  bounds_t bounds;
  double left, top, size;
  double metres; // of a whole world, here

  edge_t(tile_id_t tile, const bounds_t &all)
    : bounds(all)
    , left(tile.x * std::exp2(-tile.z))
    , top(tile.y * std::exp2(-tile.z))
    , size(std::exp2(-tile.z) / tile_units)
    , metres(tile_metres(tile) * std::exp2(tile.z))
  {
  }
  [[nodiscard]] float operator()(double x, double y) const
  {
    const double wx = left + x * size;
    const double wy = top + y * size;
    const double inside = std::min({wx - bounds.low.x, bounds.high.x - wx, wy - bounds.low.y, bounds.high.y - wy}) * metres;
    const double t = std::clamp(inside / 200, 0.0, 1.0);
    return float(t * t * (3 - 2 * t));
  }
};
} // namespace

float relief_t::at(double x, double y) const noexcept
{
  const double fx = std::clamp(x / cell_units, 0.0, double(cells));
  const double fy = std::clamp(y / cell_units, 0.0, double(cells));
  const int left = std::min(int(fx), cells - 1);
  const int top = std::min(int(fy), cells - 1);
  const float px = float(fx - left);
  const float py = float(fy - top);
  const auto *row = heights.data() + top * side + left;
  return (row[0] * (1 - px) + row[1] * px) * (1 - py) + (row[side] * (1 - px) + row[side + 1] * px) * py;
}

float land_t::at(double x, double y) const noexcept
{
  const double fx = std::clamp(x / cell_units + 1, 0.0, double(wide - 1));
  const double fy = std::clamp(y / cell_units + 1, 0.0, double(wide - 1));
  const int left = std::min(int(fx), wide - 2);
  const int top = std::min(int(fy), wide - 2);
  const float px = float(fx - left);
  const float py = float(fy - top);
  const auto *row = heights.data() + top * wide + left;
  return (row[0] * (1 - px) + row[1] * px) * (1 - py) + (row[wide] * (1 - px) + row[wide + 1] * px) * py;
}

bool all_inside(tile_id_t tile, const bounds_t &bounds) noexcept
{
  const edge_t edge(tile, bounds);
  const double low = -relief_margin;
  const double high = tile_units + relief_margin;
  return edge(low, low) >= 1 && edge(high, low) >= 1 && edge(low, high) >= 1 && edge(high, high) >= 1;
}

std::vector<std::uint32_t> relief_indices()
{
  std::vector<std::uint32_t> out;
  const auto quad = [&](int a, int b, int c, int d)
  {
    for (const int i : {a, b, c, c, b, d})
      out.push_back(std::uint32_t(i));
  };
  constexpr int side = relief_t::side;
  for (int y = 0; y < relief_t::cells; ++y)
  {
    for (int x = 0; x < relief_t::cells; ++x)
      quad(y * side + x, y * side + x + 1, (y + 1) * side + x, (y + 1) * side + x + 1);
  }
  // North, south, west, east.
  for (int i = 0; i < relief_t::cells; ++i)
  {
    const int skirt = side * side;
    quad(i, i + 1, skirt + i, skirt + i + 1);
    quad(relief_t::cells * side + i, relief_t::cells * side + i + 1, skirt + side + i, skirt + side + i + 1);
    quad(i * side, (i + 1) * side, skirt + 2 * side + i, skirt + 2 * side + i + 1);
    quad(i * side + relief_t::cells, (i + 1) * side + relief_t::cells, skirt + 3 * side + i, skirt + 3 * side + i + 1);
  }
  return out;
}

std::vector<gpu::solid_vertex_t> relief_vertices(tile_id_t tile, const std::function<float(double, double)> &height)
{
  std::vector<gpu::solid_vertex_t> out;
  out.reserve(relief_t::vertex_count);
  constexpr int side = relief_t::side;
  const float across = float(tile_metres(tile) / relief_t::cells * 2);
  for (int row = 0; row < side; ++row)
  {
    for (int column = 0; column < side; ++column)
    {
      const int x = column * cell_units;
      const int y = row * cell_units;
      const float east = height(x - cell_units, y) - height(x + cell_units, y);
      const float south = height(x, y - cell_units) - height(x, y + cell_units);
      out.push_back({std::int16_t(x), std::int16_t(y), height(x, y), facing(east, south, across)});
    }
  }
  for (int which = 0; which < 4; ++which)
  {
    for (int i = 0; i < side; ++i)
    {
      const int at = which == 0 ? i : which == 1 ? relief_t::cells * side + i : which == 2 ? i * side : i * side + relief_t::cells;
      auto hem = out[std::size_t(at)];
      hem.z -= across;
      out.push_back(hem);
    }
  }
  return out;
}

footprints_t::footprints_t(tile_id_t tile, const outlines_t &outlines)
  : _tile(tile)
  , _built(std::size_t(across) * across)
{
  constexpr float cell = float(tile_units) / across;
  // About 1.5 metres.
  const int around = std::clamp(int(std::lround(1.5 / (tile_metres(tile) / across))), 0, 8);
  std::vector<bool> inside(_built.size());
  std::vector<float> crossings;
  std::uint32_t ring = 0;
  for (const auto last : outlines.buildings)
  {
    const auto from = ring == 0 ? 0 : outlines.rings[ring - 1];
    const auto to = outlines.rings[last - 1];
    int top = across;
    int bottom = -1;
    for (auto i = from; i < to; ++i)
    {
      const int row = int(std::floor(float(outlines.corners[i].y) / cell));
      top = std::min(top, std::max(row, 0));
      bottom = std::max(bottom, std::min(row, across - 1));
    }
    for (int row = top; row <= bottom; ++row)
    {
      const float y = (float(row) + 0.5f) * cell;
      crossings.clear();
      for (auto r = ring; r < last; ++r)
      {
        const auto start = r == 0 ? 0 : outlines.rings[r - 1];
        const auto end = outlines.rings[r];
        for (auto i = start, j = end - 1; i < end; j = i++)
        {
          const auto &a = outlines.corners[i];
          const auto &b = outlines.corners[j];
          if ((float(a.y) > y) != (float(b.y) > y))
            crossings.push_back(float(b.x - a.x) * (y - float(a.y)) / float(b.y - a.y) + float(a.x));
        }
      }
      std::ranges::sort(crossings);
      for (std::size_t i = 0; i + 1 < crossings.size(); i += 2)
      {
        const int left = std::max(int(std::floor(crossings[i] / cell)), 0);
        const int right = std::min(int(std::floor(crossings[i + 1] / cell)), across - 1);
        for (int x = left; x <= right; ++x)
          inside[std::size_t(row) * across + std::size_t(x)] = true;
      }
    }
    ring = last;
  }
  // Wider by `around` to every side, across and then down.
  const auto widen = [&](const std::vector<bool> &in, std::vector<bool> &out, std::size_t step, std::size_t line)
  {
    for (std::size_t n = 0; n < across; ++n)
    {
      int last = -1000;
      for (int i = 0; i < across + around; ++i)
      {
        if (i < across && in[n * line + std::size_t(i) * step])
          last = i;
        const int at = i - around;
        if (at >= 0 && last >= at - around)
          out[n * line + std::size_t(at) * step] = true;
      }
    }
  };
  std::vector<bool> wider(_built.size());
  widen(inside, wider, 1, across);
  widen(wider, _built, across, 1);
}

bool footprints_t::built(tile_id_t tile, float x, float y) const noexcept
{
  const int levels = tile.z - _tile.z;
  const float part = float(across) / float(tile_units) / float(1 << levels);
  const int column = int(std::floor(x * part)) + (tile.x - (_tile.x << levels)) * (across >> levels);
  const int row = int(std::floor(y * part)) + (tile.y - (_tile.y << levels)) * (across >> levels);
  return column >= 0 && row >= 0 && column < across && row < across && _built[std::size_t(row) * across + std::size_t(column)];
}

relief_t build_relief(tile_id_t tile, std::span<const sample_t> samples, const relief_t *parent, const bounds_t &bounds, const footprints_t *footprints, const land_t *land)
{
  const edge_t edge(tile, bounds);
  const auto outside = [&](double x, double y) { return land ? land->at(x, y) : 0.0f; };
  // What the ground would be without points of its own, and then how far those are from that.
  const auto base = [&](double x, double y) { return parent ? parent->at(x * 0.5 + (tile.x & 1) * tile_units * 0.5, y * 0.5 + (tile.y & 1) * tile_units * 0.5) : outside(x, y); };
  std::vector<cell_t> grid(std::size_t(wide) * std::size_t(wide));
  for (const auto &sample : samples)
  {
    if (sample.kind != sample_kind_t::ground)
      continue;
    const float fx = sample.x / float(cell_units) + 1;
    const float fy = sample.y / float(cell_units) + 1;
    if (fx < 0 || fy < 0 || fx >= wide - 1 || fy >= wide - 1)
      continue;
    const int left = int(fx);
    const int top = int(fy);
    const float px = fx - float(left);
    const float py = fy - float(top);
    // The parent's ground goes over into the land at the end of the survey, and so must this.
    const float around = outside(sample.x, sample.y);
    const float off = around + (sample.z - around) * edge(sample.x, sample.y) - base(sample.x, sample.y);
    const float weights[] = {(1 - px) * (1 - py), px * (1 - py), (1 - px) * py, px * py};
    for (int i = 0; i < 4; ++i)
    {
      auto &cell = grid[std::size_t((top + i / 2) * wide + left + i % 2)];
      cell.sum += off * weights[i];
      cell.weight += weights[i];
    }
  }
  fill_gaps(grid, wide);
  const auto height = [&](int x, int y)
  {
    const auto &cell = grid[std::size_t((y + 1) * wide + x + 1)];
    const float value = base(x * cell_units, y * cell_units) + (cell.weight > 0 ? cell.sum / cell.weight : 0.0f);
    // Filled from far away it may not know where the survey ends.
    return edge(x * cell_units, y * cell_units) <= 0 ? outside(x * cell_units, y * cell_units) : value;
  };

  relief_t out;
  constexpr int side = relief_t::side;
  out.heights.reserve(std::size_t(side) * side);
  out.low = std::numeric_limits<float>::max();
  out.high = std::numeric_limits<float>::lowest();
  for (int y = 0; y < side; ++y)
  {
    for (int x = 0; x < side; ++x)
    {
      const float z = height(x, y);
      out.heights.push_back(z);
      out.low = std::min(out.low, z);
      out.high = std::max(out.high, z);
    }
  }
  out.vertices = relief_vertices(tile, [&](double x, double y) { return height(int(x) / cell_units, int(y) / cell_units); });

  std::size_t inside = 0;
  const bool sorted = std::ranges::any_of(samples, [](const sample_t &sample) { return sample.kind == sample_kind_t::plant || sample.kind == sample_kind_t::building; });
  const auto kind_of = [&](const sample_t &sample)
  {
    if (sample.kind != sample_kind_t::other || !footprints)
      return sample.kind;
    if (footprints->built(tile, sample.x, sample.y))
      return sample_kind_t::building;
    return sorted ? sample_kind_t::other : sample_kind_t::plant;
  };
  for (const auto kind : {sample_kind_t::plant, sample_kind_t::other, sample_kind_t::building})
  {
    for (const auto &sample : samples)
    {
      if (sample.x < 0 || sample.y < 0 || sample.x >= tile_units || sample.y >= tile_units)
        continue;
      inside += kind == sample_kind_t::plant ? 1 : 0;
      if (kind_of(sample) != kind)
        continue;
      const float in = edge(sample.x, sample.y);
      if (in < edge_least)
        continue;
      const float ground = out.at(sample.x, sample.y);
      const float around = outside(sample.x, sample.y);
      const float above = sample.z - (around + (ground - around) / in);
      // A few points of any scan are of birds, or of nothing. And what nobody told from a tree is one
      // only if it is higher than a car.
      const float least = kind == sample_kind_t::plant && sample.kind == sample_kind_t::other ? 2.5f : 0.4f;
      if (above < least || above > 400)
        continue;
      // Trees are dark inside and below; what they throw back tells one leaf from the next.
      float bright = 0.9f + 0.4f * (float(sample.shade) / 255 - 0.5f);
      if (kind == sample_kind_t::plant)
        bright *= 0.72f + 0.38f * std::min(above / 14, 1.0f);
      const auto level = std::uint8_t(std::lround(std::clamp(bright, 0.0f, 1.0f) * 255));
      out.points.push_back({to_unit(sample.x), to_unit(sample.y), ground + above, {level, level, level, 255}});
    }
    if (kind == sample_kind_t::plant)
      out.plants = std::uint32_t(out.points.size());
    else if (kind == sample_kind_t::other)
      out.others = std::uint32_t(out.points.size()) - out.plants;
  }
  out.spacing = float(tile_metres(tile) / std::sqrt(double(std::max<std::size_t>(inside, 1))));
  return out;
}

namespace
{
using corner_t = gpu::fill_vertex_t;

// What of a ring is in the tile.
void cut_ring(std::span<const corner_t> ring, std::vector<corner_t> &out)
{
  std::vector<corner_t> from(ring.begin(), ring.end());
  for (int side = 0; side < 4 && !from.empty(); ++side)
  {
    const auto value = [&](const corner_t &p) { return side < 2 ? int(p.x) : int(p.y); };
    const int at = side % 2 ? tile_units : 0;
    const auto in = [&](const corner_t &p) { return side % 2 ? value(p) <= at : value(p) >= at; };
    out.clear();
    for (std::size_t i = 0; i < from.size(); ++i)
    {
      const auto &a = from[i];
      const auto &b = from[(i + 1) % from.size()];
      if (in(a))
        out.push_back(a);
      if (in(a) != in(b))
      {
        const double t = double(at - value(a)) / (value(b) - value(a));
        corner_t cut{std::int16_t(std::lround(a.x + (b.x - a.x) * t)), std::int16_t(std::lround(a.y + (b.y - a.y) * t))};
        (side < 2 ? cut.x : cut.y) = std::int16_t(at);
        out.push_back(cut);
      }
    }
    from = out;
  }
  out = std::move(from);
}

// Samples by where they are, so that a building looks only at those round it.
class bins_t
{
public:
  static constexpr int across = 256;
  explicit bins_t(std::span<const sample_t> samples)
    : _samples(samples)
    , _starts(std::size_t(across) * across + 1)
    , _order(samples.size())
  {
    for (const auto &sample : samples)
      ++_starts[bin(sample.x, sample.y) + 1];
    for (std::size_t i = 1; i < _starts.size(); ++i)
      _starts[i] += _starts[i - 1];
    auto next = _starts;
    for (std::size_t i = 0; i < samples.size(); ++i)
      _order[next[bin(samples[i].x, samples[i].y)]++] = std::uint32_t(i);
  }

  template <typename Function>
  void each(float left, float top, float right, float bottom, Function &&function) const
  {
    for (int y = cell(top); y <= cell(bottom); ++y)
    {
      const auto row = std::size_t(y) * across;
      for (auto i = _starts[row + std::size_t(cell(left))]; i < _starts[row + std::size_t(cell(right)) + 1]; ++i)
        function(_samples[_order[i]]);
    }
  }

private:
  static int cell(float v)
  {
    return std::clamp(int(v / (float(tile_units) / across)), 0, across - 1);
  }
  static std::size_t bin(float x, float y)
  {
    return std::size_t(cell(y)) * across + std::size_t(cell(x));
  }
  std::span<const sample_t> _samples;
  std::vector<std::uint32_t> _starts;
  std::vector<std::uint32_t> _order;
};

bool is_inside(const std::vector<std::vector<corner_t>> &rings, float x, float y)
{
  bool inside = false;
  for (const auto &ring : rings)
  {
    for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
    {
      const auto &a = ring[i];
      const auto &b = ring[j];
      if ((float(a.y) > y) != (float(b.y) > y) && x < float(b.x - a.x) * (y - float(a.y)) / float(b.y - a.y) + float(a.x))
        inside = !inside;
    }
  }
  return inside;
}
// Makes the walls and the roof of one building after another.
class raiser_t
{
public:
  explicit raiser_t(solids_t &out)
    : _out(out)
  {
  }

  // `points` are metres from `corner`. The roof is `lift` over them, and nowhere under `least`.
  void raise(const std::vector<std::vector<corner_t>> &rings, const std::vector<roof_point_t> &points, std::array<float, 2> corner, double metre, float lift, float least, float floor)
  {
    _corner = corner;
    _metre = metre;
    _lift = lift;
    _least = least;
    _floor = floor;
    _rings.clear();
    for (const auto &ring : rings)
    {
      auto &to = _rings.emplace_back();
      for (const auto &p : ring)
        to.push_back({(p.x - corner[0]) * metre, (p.y - corner[1]) * metre});
    }
    _roof = roof_t::fit(_rings, points);
    if (_roof.high + lift - floor > 500)
      return;
    ++_out.buildings;
    _out.low = std::min(_out.low, floor);
    cover(rings);
    walls(rings);
    steps();
  }

private:
  using place_t = std::array<double, 2>;

  [[nodiscard]] float height(int part, place_t at) const
  {
    return std::max(float(_roof.height(part, at[0], at[1])) + _lift, _least);
  }

  std::uint32_t add(place_t at, float z, std::array<std::uint8_t, 4> look)
  {
    _out.high = std::max(_out.high, z);
    _out.vertices.push_back({to_unit(float(at[0] / _metre) + _corner[0]), to_unit(float(at[1] / _metre) + _corner[1]), z, look});
    return std::uint32_t(_out.vertices.size() - 1);
  }

  void cover(const std::vector<std::vector<corner_t>> &rings)
  {
    std::vector<place_t> places;
    for (const auto &ring : _rings)
      places.insert(places.end(), ring.begin(), ring.end());
    const auto triangles = mapbox::earcut<std::uint32_t>(rings);
    _made.clear();
    for (std::size_t i = 0; i + 2 < triangles.size(); i += 3)
      cover(0, {places[triangles[i]], places[triangles[i + 1]], places[triangles[i + 2]]});
  }

  // A part of the plan with no corner that goes inwards.
  void cover(int at, std::vector<place_t> part)
  {
    const auto &node = _roof.nodes[std::size_t(at)];
    if (node.before >= 0)
    {
      std::vector<place_t> before, after;
      for (std::size_t i = 0; i < part.size(); ++i)
      {
        const auto &a = part[i];
        const auto &b = part[(i + 1) % part.size()];
        const double da = a[0] * node.nx + a[1] * node.ny - node.d;
        const double db = b[0] * node.nx + b[1] * node.ny - node.d;
        (da > 0 ? after : before).push_back(a);
        if ((da > 0) != (db > 0))
        {
          const place_t cut{a[0] + (b[0] - a[0]) * da / (da - db), a[1] + (b[1] - a[1]) * da / (da - db)};
          before.push_back(cut);
          after.push_back(cut);
        }
      }
      if (before.size() >= 3)
        cover(node.before, std::move(before));
      if (after.size() >= 3)
        cover(node.after, std::move(after));
      return;
    }
    const auto &plane = _roof.planes[std::size_t(node.plane)];
    const auto look = facing(float(-plane.a), float(-plane.b), 1);
    _part.clear();
    for (const auto &p : part)
    {
      const auto x = std::uint16_t(to_unit(float(p[0] / _metre) + _corner[0]));
      const auto y = std::uint16_t(to_unit(float(p[1] / _metre) + _corner[1]));
      const auto [found, fresh] = _made.try_emplace(std::uint64_t(at) << 32 | std::uint64_t(x) << 16 | y);
      if (fresh)
        found->second = add(p, height(at, p), look);
      if (_part.empty() || (_part.back() != found->second && _part.front() != found->second))
        _part.push_back(found->second);
    }
    for (std::size_t i = 2; i < _part.size(); ++i)
      _out.indices.insert(_out.indices.end(), {_part[0], _part[i - 1], _part[i]});
  }

  void wall(place_t a, place_t b, std::array<float, 2> top, std::array<float, 2> bottom, place_t outward)
  {
    const auto above = facing(float(outward[0]), float(outward[1]), 0);
    const auto below = facing(float(outward[0]), float(outward[1]), 0, 0.72f);
    const auto at = add(a, top[0], above);
    add(b, top[1], above);
    add(a, bottom[0], below);
    add(b, bottom[1], below);
    for (const std::uint32_t i : {0, 1, 2, 2, 1, 3})
      _out.indices.push_back(at + i);
  }

  // Where a line from `from` along `way` crosses those that cut the roof, as parts of `way`.
  void crossings(place_t from, place_t way, double length)
  {
    for (const auto &node : _roof.nodes)
    {
      const double slope = way[0] * node.nx + way[1] * node.ny;
      if (node.before < 0 || std::abs(slope) < 1e-9)
        continue;
      if (const double t = (node.d - from[0] * node.nx - from[1] * node.ny) / slope; t > 0 && t < length)
        _cuts.push_back(t);
    }
  }

  void walls(const std::vector<std::vector<corner_t>> &rings)
  {
    for (std::size_t r = 0; r < rings.size(); ++r)
    {
      const auto &corners = rings[r];
      double area = 0;
      for (std::size_t i = 0; i < corners.size(); ++i)
      {
        const auto &a = corners[i];
        const auto &b = corners[(i + 1) % corners.size()];
        area += double(a.x) * b.y - double(b.x) * a.y;
      }
      // Out of the building, which is into a yard.
      const double outward = (area > 0) == (r == 0) ? 1 : -1;
      for (std::size_t i = 0; i < corners.size(); ++i)
      {
        const auto &a = corners[i];
        const auto &b = corners[(i + 1) % corners.size()];
        // No wall where the tile ends in the middle of a building.
        if ((a.x == b.x && (a.x == 0 || a.x == tile_units)) || (a.y == b.y && (a.y == 0 || a.y == tile_units)))
          continue;
        const auto from = _rings[r][i];
        const auto to = _rings[r][(i + 1) % corners.size()];
        const double length = std::hypot(to[0] - from[0], to[1] - from[1]);
        if (length == 0)
          continue;
        const place_t way{(to[0] - from[0]) / length, (to[1] - from[1]) / length};
        const place_t out{way[1] * outward, -way[0] * outward};
        const auto at = [&](double t) { return place_t{from[0] + way[0] * t, from[1] + way[1] * t}; };
        const auto part_of = [&](double t) { return _roof.part_at(at(t)[0] - out[0] * 0.02, at(t)[1] - out[1] * 0.02); };
        _cuts.assign({0});
        crossings(from, way, length);
        std::ranges::sort(_cuts);
        _cuts.push_back(length);
        for (std::size_t k = 0; k + 1 < _cuts.size();)
        {
          const int part = part_of((_cuts[k] + _cuts[k + 1]) * 0.5);
          std::size_t end = k + 1;
          while (end + 1 < _cuts.size() && part_of((_cuts[end] + _cuts[end + 1]) * 0.5) == part)
            ++end;
          const auto a2 = at(_cuts[k]);
          const auto b2 = at(_cuts[end]);
          wall(a2, b2, {height(part, a2), height(part, b2)}, {_floor, _floor}, out);
          k = end;
        }
      }
    }
  }

  [[nodiscard]] bool is_in(place_t at) const
  {
    bool inside = false;
    for (const auto &ring : _rings)
    {
      for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
      {
        if ((ring[i][1] > at[1]) != (ring[j][1] > at[1]) && at[0] < (ring[j][0] - ring[i][0]) * (at[1] - ring[i][1]) / (ring[j][1] - ring[i][1]) + ring[i][0])
          inside = !inside;
      }
    }
    return inside;
  }

  // The walls inside: where the roof is cut, and one side is higher than the other.
  void steps()
  {
    for (std::size_t n = 0; n < _roof.nodes.size(); ++n)
    {
      const auto &node = _roof.nodes[n];
      if (node.before < 0)
        continue;
      const place_t from{node.nx * node.d, node.ny * node.d};
      const place_t way{-node.ny, node.nx};
      _cuts.clear();
      for (const auto &ring : _rings)
      {
        for (std::size_t i = 0; i < ring.size(); ++i)
        {
          const auto &a = ring[i];
          const auto &b = ring[(i + 1) % ring.size()];
          const double da = a[0] * node.nx + a[1] * node.ny - node.d;
          const double db = b[0] * node.nx + b[1] * node.ny - node.d;
          if ((da > 0) == (db > 0))
            continue;
          const double part = da / (da - db);
          _cuts.push_back((a[0] + (b[0] - a[0]) * part - from[0]) * way[0] + (a[1] + (b[1] - a[1]) * part - from[1]) * way[1]);
        }
      }
      if (_cuts.size() < 2)
        continue;
      const auto [low, high] = std::ranges::minmax(_cuts);
      const place_t start{from[0] + way[0] * low, from[1] + way[1] * low};
      for (auto &cut : _cuts)
        cut -= low;
      crossings(start, way, high - low);
      std::ranges::sort(_cuts);
      for (std::size_t k = 0; k + 1 < _cuts.size(); ++k)
      {
        const auto at = [&](double t) { return place_t{start[0] + way[0] * t, start[1] + way[1] * t}; };
        const auto middle = at((_cuts[k] + _cuts[k + 1]) * 0.5);
        if (_cuts[k + 1] - _cuts[k] < 0.05 || !reaches(n, middle) || !is_in(middle))
          continue;
        const int before = _roof.part_at(middle[0] - node.nx * 0.01, middle[1] - node.ny * 0.01);
        const int after = _roof.part_at(middle[0] + node.nx * 0.01, middle[1] + node.ny * 0.01);
        if (before == after)
          continue;
        const auto a = at(_cuts[k]);
        const auto b = at(_cuts[k + 1]);
        const std::array one{height(before, a), height(before, b)};
        const std::array other{height(after, a), height(after, b)};
        if (std::abs(one[0] - other[0]) < 0.05f && std::abs(one[1] - other[1]) < 0.05f)
          continue;
        if (one[0] + one[1] > other[0] + other[1])
          wall(a, b, one, other, {node.nx, node.ny});
        else
          wall(a, b, other, one, {-node.nx, -node.ny});
      }
    }
  }

  // Whether that place is in the part that this node cuts.
  [[nodiscard]] bool reaches(std::size_t node, place_t place) const
  {
    std::size_t at = 0;
    while (at != node && _roof.nodes[at].before >= 0)
    {
      const auto &over = _roof.nodes[at];
      at = std::size_t(place[0] * over.nx + place[1] * over.ny > over.d ? over.after : over.before);
    }
    return at == node;
  }

  solids_t &_out;
  std::array<float, 2> _corner{};
  double _metre = 1;
  float _lift = 0;
  float _least = 0;
  float _floor = 0;
  std::vector<std::vector<place_t>> _rings;
  roof_t _roof;
  std::vector<double> _cuts;
  std::vector<std::uint32_t> _part;
  std::unordered_map<std::uint64_t, std::uint32_t> _made; // the roof's corners, by part and place
};
} // namespace

solids_t build_solids(tile_id_t tile, const outlines_t &outlines, std::span<const sample_t> samples, const bounds_t &bounds, const land_t *land)
{
  solids_t out;
  if (outlines.buildings.empty() || samples.empty())
    return out;
  // What the ground is round a building, from the same points.
  const auto ground = build_relief(tile, samples, nullptr, bounds, nullptr, land);
  const edge_t edge(tile, bounds);
  const bins_t bins(samples);
  std::vector<std::vector<corner_t>> rings;
  std::vector<roof_point_t> tops;
  raiser_t raiser(out);
  const double metre = tile_metres(tile) / tile_units;
  std::uint32_t ring = 0;
  out.low = std::numeric_limits<float>::max();
  out.high = std::numeric_limits<float>::lowest();
  for (const auto last : outlines.buildings)
  {
    rings.clear();
    for (; ring < last; ++ring)
    {
      const std::uint32_t start = ring == 0 ? 0 : outlines.rings[ring - 1];
      std::vector<corner_t> kept;
      cut_ring(std::span(outlines.corners).subspan(start, outlines.rings[ring] - start), kept);
      if (kept.size() >= 3)
        rings.push_back(std::move(kept));
      else if (rings.empty())
        break; // the outside is not here, so its yards are not either
    }
    ring = last;
    if (rings.empty())
      continue;
    float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
    float base = 1e9f;
    for (const auto &p : rings.front())
    {
      left = std::min(left, float(p.x));
      right = std::max(right, float(p.x));
      top = std::min(top, float(p.y));
      bottom = std::max(bottom, float(p.y));
      base = std::min(base, ground.at(p.x, p.y));
    }
    const float in = edge((left + right) * 0.5, (top + bottom) * 0.5);
    if (in < edge_least)
      continue;
    // Of a building's own points if the survey knows them, and else of all that is not on the ground.
    for (const bool sure : {true, false})
    {
      tops.clear();
      bins.each(left, top, right, bottom,
                [&](const sample_t &sample)
                {
                  if (sure ? sample.kind == sample_kind_t::building : sample.kind != sample_kind_t::ground)
                  {
                    if (is_inside(rings, sample.x, sample.y))
                      tops.push_back({float((sample.x - left) * metre), float((sample.y - top) * metre), sample.z});
                  }
                });
      if (tops.size() >= 3)
        break;
    }
    if (tops.size() < 3)
      continue;
    const float middle = ground.at((left + right) * 0.5, (top + bottom) * 0.5);
    const float around = land ? land->at((left + right) * 0.5, (top + bottom) * 0.5) : 0.0f;
    // As far over the ground that is drawn as it was measured to be over the real one.
    const float lift = middle - (around + (middle - around) / in);
    const float floor = base - 4; // the ground that is drawn may be lower than this one
    raiser.raise(rings, tops, {left, top}, metre, lift, base + 2, floor);
  }
  if (out.buildings == 0)
    out.low = out.high = 0;
  return out;
}
} // namespace tessera
