#include "shore.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "tessera/view.h"

namespace tessera
{
namespace
{
constexpr int cell_units = 64;
constexpr int cells = tile_units / cell_units + 1;

// How much the reach may grow for each unit along the shore.
constexpr float slope = 0.5f;

int cell_of(float v) noexcept
{
  return std::clamp(int(v) / cell_units, 0, cells - 1);
}

template <typename Function>
void each_cell(float left, float top, float right, float bottom, Function &&function)
{
  for (int y = cell_of(top); y <= cell_of(bottom); ++y)
  {
    for (int x = cell_of(left); x <= cell_of(right); ++x)
      function(std::size_t(y) * cells + std::size_t(x));
  }
}

// The cells round one, as far as anything is looked for, the nearest first.
struct step_t
{
  int x, y;
  float least; // no point of the one is nearer to a point of the other
};
constexpr int cells_out = int(shore_most) / cell_units + 1;

std::array<step_t, std::size_t(2 * cells_out + 1) * std::size_t(2 * cells_out + 1)> make_steps()
{
  std::array<step_t, std::size_t(2 * cells_out + 1) * std::size_t(2 * cells_out + 1)> out{};
  auto *to = out.data();
  for (int y = -cells_out; y <= cells_out; ++y)
  {
    for (int x = -cells_out; x <= cells_out; ++x)
      *to++ = {x, y, float(cell_units) * std::hypot(float(std::max(std::abs(x) - 1, 0)), float(std::max(std::abs(y) - 1, 0)))};
  }
  std::ranges::stable_sort(out, {}, &step_t::least);
  return out;
}
} // namespace

void measure_shores(std::span<gpu::line_segment_t> segments)
{
  if (segments.empty())
    return;
  static const auto nearby = make_steps();
  // The segments by the cells of a grid their boxes touch, in one list: where each cell's begin, and
  // then all of them.
  std::vector<std::uint32_t> begins(std::size_t(cells) * cells + 1);
  const auto each_cell_of = [](const gpu::line_segment_t &s, auto &&function)
  { each_cell(float(std::min(s.x0, s.x1)), float(std::min(s.y0, s.y1)), float(std::max(s.x0, s.x1)), float(std::max(s.y0, s.y1)), function); };
  for (const auto &s : segments)
    each_cell_of(s, [&](std::size_t cell) { ++begins[cell + 1]; });
  for (std::size_t i = 1; i < begins.size(); ++i)
    begins[i] += begins[i - 1];
  std::vector<std::uint32_t> held(begins.back());
  auto ends = begins;
  for (std::uint32_t i = 0; i < segments.size(); ++i)
    each_cell_of(segments[i], [&](std::size_t cell) { held[ends[cell]++] = i; });

  // Looked for every so often, not from each of the many short pieces a rough coast is made of.
  constexpr float often = 24;
  float since = often;
  for (std::size_t i = 0; i < segments.size(); ++i)
  {
    auto &s = segments[i];
    const float dx = float(s.x1 - s.x0);
    const float dy = float(s.y1 - s.y0);
    const float length = std::sqrt(dx * dx + dy * dy);
    s.along = shore_most;
    // It may be no more than this in the end (below), so there is no need to look further.
    if (i > 0 && segments[i - 1].x1 == s.x0 && segments[i - 1].y1 == s.y0)
      s.along = std::min(s.along, segments[i - 1].along + slope * length);
    else
      since = often;
    since += length;
    if (length == 0 || since < often)
      continue;
    since = 0;
    // Into the polygon: to the right of the way the segment goes, with y down.
    const float in_x = -dy / length;
    const float in_y = dx / length;
    const int steps = 1 + int(length / (shore_most / 4));
    for (int step = 0; step < steps; ++step)
    {
      const float part = (float(step) + 0.5f) / float(steps);
      const float x = float(s.x0) + dx * part;
      const float y = float(s.y0) + dy * part;
      const int column = cell_of(x);
      const int line = cell_of(y);
      for (const auto &[right, down, least] : nearby)
      {
        if (least >= s.along)
          break;
        const int cell_x = column + right;
        const int cell_y = line + down;
        if (cell_x < 0 || cell_y < 0 || cell_x >= cells || cell_y >= cells)
          continue;
        // A cell none of which is within 60 degrees of straight ahead, going by the circle round it.
        constexpr float around = float(cell_units) * 0.7072f + 1;
        const float mid_x = (float(cell_x) + 0.5f) * float(cell_units) - x;
        const float mid_y = (float(cell_y) + 0.5f) * float(cell_units) - y;
        const float forward = mid_x * in_x + mid_y * in_y;
        const float aside = std::abs(mid_x * in_y - mid_y * in_x);
        if (forward < -around || aside * 0.5f - forward * 0.8660f > around)
          continue;
        const auto cell = std::size_t(cell_y) * cells + std::size_t(cell_x);
        for (auto at = begins[cell]; at < begins[cell + 1]; ++at)
        {
          const auto &o = segments[held[at]];
          const float ox = float(o.x1 - o.x0);
          const float oy = float(o.y1 - o.y0);
          // The other shore faces this one; the same one round a bend mostly does not.
          if (ox * dx + oy * dy > 0)
            continue;
          const float squared = ox * ox + oy * oy;
          const float nearest = squared > 0 ? std::clamp(((x - float(o.x0)) * ox + (y - float(o.y0)) * oy) / squared, 0.0f, 1.0f) : 0.0f;
          const float to_x = float(o.x0) + ox * nearest - x;
          const float to_y = float(o.y0) + oy * nearest - y;
          const float ahead = to_x * in_x + to_y * in_y;
          const float distance = to_x * to_x + to_y * to_y;
          // Within 60 degrees of straight ahead.
          if (ahead > 0 && distance < s.along * s.along && 4 * ahead * ahead > distance)
            s.along = std::sqrt(distance);
        }
      }
    }
  }

  // Now along each line of segments, and round where it is closed.
  std::vector<std::uint8_t> round(segments.size());
  for (std::size_t from = 0, to = 0; from < segments.size(); from = to)
  {
    const auto meet = [&](std::size_t a, std::size_t b) { return segments[a].x1 == segments[b].x0 && segments[a].y1 == segments[b].y0; };
    for (to = from + 1; to < segments.size() && meet(to - 1, to);)
      ++to;
    const std::size_t count = to - from;
    const bool closed = meet(to - 1, from);
    // From one segment to the next it changes no faster than the shore goes on, or the line's inner
    // edge would be all steps. Twice round, for what goes past the first point.
    const auto smooth = [&](std::size_t a, std::size_t b)
    {
      const auto &s = segments[a];
      segments[b].along = std::min(segments[b].along, s.along + slope * std::hypot(float(s.x1 - s.x0), float(s.y1 - s.y0)));
    };
    const std::size_t joints = closed ? count * 2 : count - 1;
    for (std::size_t i = 0; i < joints; ++i)
      smooth(from + i % count, from + (i + 1) % count);
    for (std::size_t i = joints; i-- > 0;)
      smooth(from + (i + 1) % count, from + i % count);
    for (std::size_t i = 0; i < (closed ? count : count - 1); ++i)
    {
      const auto a = from + i;
      const auto b = from + (i + 1) % count;
      const auto &s = segments[a];
      const auto &o = segments[b];
      // Round a headland there is a gap between the two to fill. In a corner of the water a round end
      // would lie on the land.
      if (float(s.x1 - s.x0) * float(o.y1 - o.y0) - float(s.y1 - s.y0) * float(o.x1 - o.x0) < 0)
      {
        round[a] |= shore_round_end;
        round[b] |= shore_round_start;
      }
    }
  }
  // Lines from both sides meet in the middle, and a little over.
  for (std::size_t i = 0; i < segments.size(); ++i)
    segments[i].along = segments[i].along * 0.6f + 2 * shore_most * float(round[i]);
}
} // namespace tessera
