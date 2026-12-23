#include "tessera/relief.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include <mapbox/earcut.hpp>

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
  std::vector<float> tops;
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
                      tops.push_back(sample.z);
                  }
                });
      if (tops.size() >= 3)
        break;
    }
    if (tops.size() < 3)
      continue;
    // Higher than most of the roof and lower than its chimneys.
    const auto nth = tops.begin() + std::ptrdiff_t(tops.size() * 7 / 10);
    std::ranges::nth_element(tops, nth);
    const float middle = ground.at((left + right) * 0.5, (top + bottom) * 0.5);
    const float around = land ? land->at((left + right) * 0.5, (top + bottom) * 0.5) : 0.0f;
    // As far over the ground that is drawn as it was measured to be over the real one.
    const float roof = std::max(*nth - (around + (middle - around) / in) + middle, base + 2.0f);
    const float floor = base - 4; // the ground that is drawn may be lower than this one
    if (roof - floor > 500)
      continue;
    ++out.buildings;
    out.low = std::min(out.low, floor);
    out.high = std::max(out.high, roof);

    const auto first = std::uint32_t(out.vertices.size());
    for (const auto &corners : rings)
    {
      for (const auto &p : corners)
        out.vertices.push_back({p.x, p.y, roof, facing(0, 0, 1)});
    }
    for (const auto index : mapbox::earcut<std::uint32_t>(rings))
      out.indices.push_back(first + index);
    const float dark = 0.72f;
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
      const float outward = (area > 0) == (r == 0) ? 1.0f : -1.0f;
      for (std::size_t i = 0; i < corners.size(); ++i)
      {
        const auto &a = corners[i];
        const auto &b = corners[(i + 1) % corners.size()];
        const float dx = float(b.x - a.x);
        const float dy = float(b.y - a.y);
        // No wall where the tile ends in the middle of a building.
        if ((dx == 0 && (a.x == 0 || a.x == tile_units)) || (dy == 0 && (a.y == 0 || a.y == tile_units)))
          continue;
        const auto at = std::uint32_t(out.vertices.size());
        const auto above = facing(dy * outward, -dx * outward, 0);
        const auto below = facing(dy * outward, -dx * outward, 0, dark);
        out.vertices.insert(out.vertices.end(), {{a.x, a.y, roof, above}, {b.x, b.y, roof, above}, {a.x, a.y, floor, below}, {b.x, b.y, floor, below}});
        for (const std::uint32_t i2 : {0, 1, 2, 2, 1, 3})
          out.indices.push_back(at + i2);
      }
    }
  }
  if (out.buildings == 0)
    out.low = out.high = 0;
  return out;
}
} // namespace tessera
