#include "roof.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <optional>

namespace tessera
{
namespace
{
// A point so far over or under a plane, metres, is not of it at all.
constexpr double reach = 0.4;
constexpr double near_plane = 0.15;
constexpr std::size_t points_most = 5000;
constexpr std::size_t planes_most = 16;
constexpr std::size_t nodes_most = 63;
// Steeper than some 70 degrees is a wall.
constexpr double steepest = 2.8;

// The points of a part end some way before it does, and it may go on so much higher or lower, metres.
constexpr double beyond = 0.6;

using direction_t = std::array<double, 2>;

struct line_t
{
  double nx;
  double ny;
  double d;
};

// Least squares, for z = a * x + b * y + c.
struct sums_t
{
  double n = 0, x = 0, y = 0, z = 0, xx = 0, xy = 0, yy = 0, xz = 0, yz = 0;

  void add(const roof_point_t &p)
  {
    ++n, x += p.x, y += p.y, z += p.z;
    xx += double(p.x) * p.x, xy += double(p.x) * p.y, yy += double(p.y) * p.y;
    xz += double(p.x) * p.z, yz += double(p.y) * p.z;
  }
  [[nodiscard]] roof_t::plane_t level() const
  {
    return {0, 0, z / n};
  }
  // That only slopes along a direction.
  [[nodiscard]] roof_t::plane_t along(direction_t way) const
  {
    const double u = (x * way[0] + y * way[1]) / n;
    const double uu = (xx * way[0] * way[0] + 2 * xy * way[0] * way[1] + yy * way[1] * way[1]) / n - u * u;
    const double uz = (xz * way[0] + yz * way[1]) / n - u * z / n;
    const double slope = uu > 1e-9 ? uz / uu : 0;
    return {slope * way[0], slope * way[1], z / n - slope * u};
  }
  [[nodiscard]] std::optional<roof_t::plane_t> any() const
  {
    if (n < 3)
      return std::nullopt;
    const double mx = x / n, my = y / n, mz = z / n;
    const double sxx = xx / n - mx * mx, sxy = xy / n - mx * my, syy = yy / n - my * my;
    const double sxz = xz / n - mx * mz, syz = yz / n - my * mz;
    const double det = sxx * syy - sxy * sxy;
    // Points on a line are of any plane.
    if (det < 1e-3 * (sxx + syy) * (sxx + syy) || sxx + syy < 1e-6)
      return std::nullopt;
    const double a = (sxz * syy - syz * sxy) / det;
    const double b = (syz * sxx - sxz * sxy) / det;
    return roof_t::plane_t{a, b, mz - a * mx - b * my};
  }
};

double over(const roof_t::plane_t &plane, const roof_point_t &p)
{
  return p.z - (plane.a * p.x + plane.b * p.y + plane.c);
}

// The ways the walls go: the one with most of them, and the next if there is one.
std::vector<direction_t> ways_of(std::span<const std::vector<std::array<double, 2>>> rings)
{
  constexpr int steps = 45; // of a right angle
  constexpr double quarter = std::numbers::pi / 2;
  std::array<double, steps> length{};
  std::array<double, steps> offset{};
  double all = 0;
  for (const auto &ring : rings)
  {
    for (std::size_t i = 0; i < ring.size(); ++i)
    {
      const auto &a = ring[i];
      const auto &b = ring[(i + 1) % ring.size()];
      const double far = std::hypot(b[0] - a[0], b[1] - a[1]);
      if (far < 0.5)
        continue;
      double turn = std::fmod(std::atan2(b[1] - a[1], b[0] - a[0]) + 2 * std::numbers::pi, quarter);
      const int step = std::min(int(turn / quarter * steps), steps - 1);
      all += far;
      for (int near = -1; near <= 1; ++near)
      {
        const int to = (step + near + steps) % steps;
        const double middle = (to + 0.5) * quarter / steps;
        double from = turn - middle;
        from -= std::round(from / quarter) * quarter;
        length[std::size_t(to)] += far;
        offset[std::size_t(to)] += far * from;
      }
    }
  }
  std::vector<direction_t> out;
  int first = -1;
  for (int round = 0; round < 2; ++round)
  {
    int best = -1;
    for (int i = 0; i < steps; ++i)
    {
      const int apart = first < 0 ? steps : std::min(std::abs(i - first), steps - std::abs(i - first));
      if (apart >= 6 && (best < 0 || length[std::size_t(i)] > length[std::size_t(best)]))
        best = i;
    }
    if (best < 0 || length[std::size_t(best)] <= all * (round == 0 ? 0 : 0.2))
      break;
    const double turn = (best + 0.5) * quarter / steps + offset[std::size_t(best)] / length[std::size_t(best)];
    out.push_back({std::cos(turn), std::sin(turn)});
    out.push_back({-std::sin(turn), std::cos(turn)});
    first = best;
  }
  return out;
}

class fitter_t
{
public:
  fitter_t(roof_t &out, std::vector<roof_point_t> points, std::vector<direction_t> ways)
    : _out(out)
    , _points(std::move(points))
    , _ways(std::move(ways))
  {
  }

  bool run()
  {
    find_planes();
    const auto count = _points.size();
    if (_out.planes.empty())
      return false;
    _costs.resize(count * _out.planes.size());
    for (std::size_t i = 0; i < count; ++i)
    {
      for (std::size_t k = 0; k < _out.planes.size(); ++k)
      {
        const double far = over(_out.planes[k], _points[i]) / reach;
        _costs[i * _out.planes.size() + k] = float(std::min(far * far, 1.0));
      }
    }
    // What a cut has to explain: some square metres of roof, and more of a large one.
    _worth = std::max(5.0, 0.008 * double(count));
    std::vector<std::uint32_t> all(count);
    std::iota(all.begin(), all.end(), 0u);
    const auto [plane, cost] = best_of(all);
    _out.nodes.push_back({.plane = plane});
    const double left = cut(0, all, cost, 0);
    if (left > 0.65 * double(count))
      return false;
    std::vector<std::vector<float>> heights(_out.nodes.size());
    for (const auto &p : _points)
    {
      const auto part = std::size_t(_out.part_at(p.x, p.y));
      if (std::abs(over(_out.planes[std::size_t(_out.nodes[part].plane)], p)) < reach)
        heights[part].push_back(p.z);
    }
    _out.high = -1e9;
    for (std::size_t i = 0; i < heights.size(); ++i)
    {
      auto &z = heights[i];
      if (z.empty())
        continue;
      std::ranges::sort(z);
      _out.nodes[i].low = z[z.size() / 50] - beyond;
      _out.nodes[i].high = z[z.size() - 1 - z.size() / 50] + beyond;
      _out.high = std::max(_out.high, _out.nodes[i].high);
    }
    return true;
  }

private:
  struct choice_t
  {
    int plane;
    double cost;
  };

  std::uint32_t random(std::uint32_t below)
  {
    _seed = _seed * 1664525u + 1013904223u;
    return std::uint32_t((std::uint64_t(_seed) * below) >> 32);
  }

  // The plane through each point's neighbours, where they are on one.
  std::vector<std::optional<roof_t::plane_t>> planes_here() const
  {
    float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
    for (const auto &p : _points)
    {
      left = std::min(left, p.x), right = std::max(right, p.x);
      top = std::min(top, p.y), bottom = std::max(bottom, p.y);
    }
    const double area = std::max(double(right - left) * (bottom - top), 1.0);
    const double radius = std::clamp(std::sqrt(10 * area / double(_points.size()) / std::numbers::pi), 0.8, 4.0);
    const int columns = int((right - left) / radius) + 1;
    const int rows = int((bottom - top) / radius) + 1;
    const auto column = [&](const roof_point_t &p) { return std::min(int((p.x - left) / radius), columns - 1); };
    const auto row = [&](const roof_point_t &p) { return std::min(int((p.y - top) / radius), rows - 1); };
    std::vector<std::uint32_t> starts(std::size_t(columns) * std::size_t(rows) + 1);
    for (const auto &p : _points)
      ++starts[std::size_t(row(p) * columns + column(p)) + 1];
    std::partial_sum(starts.begin(), starts.end(), starts.begin());
    auto next = starts;
    std::vector<std::uint32_t> order(_points.size());
    for (std::size_t i = 0; i < _points.size(); ++i)
      order[next[std::size_t(row(_points[i]) * columns + column(_points[i]))]++] = std::uint32_t(i);

    std::vector<std::optional<roof_t::plane_t>> out(_points.size());
    std::vector<roof_point_t> round;
    for (std::size_t i = 0; i < _points.size(); ++i)
    {
      const auto &p = _points[i];
      round.clear();
      sums_t sums;
      for (int y = std::max(row(p) - 1, 0); y <= std::min(row(p) + 1, rows - 1); ++y)
      {
        const int from = std::max(column(p) - 1, 0);
        const int to = std::min(column(p) + 1, columns - 1);
        for (auto at = starts[std::size_t(y * columns + from)]; at < starts[std::size_t(y * columns + to) + 1]; ++at)
        {
          const auto &q = _points[order[at]];
          if ((q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y) > radius * radius)
            continue;
          round.push_back(q);
          sums.add(q);
        }
      }
      if (round.size() < 5)
        continue;
      const auto plane = sums.any();
      if (!plane || std::hypot(plane->a, plane->b) > steepest)
        continue;
      double off = 0;
      for (const auto &q : round)
        off += over(*plane, q) * over(*plane, q);
      if (off < double(round.size()) * 0.1 * 0.1)
        out[i] = plane;
    }
    return out;
  }

  // A roof goes as its walls do, or is level, where that fits as well.
  roof_t::plane_t straighten(const roof_t::plane_t &plane, const sums_t &sums) const
  {
    const double slope = std::hypot(plane.a, plane.b);
    if (slope < 0.035)
      return sums.level();
    for (const auto &way : _ways)
    {
      if (std::abs(plane.a * way[0] + plane.b * way[1]) > slope * std::cos(8 * std::numbers::pi / 180))
        return sums.along(way);
    }
    return plane;
  }

  void find_planes()
  {
    const auto here = planes_here();
    std::vector<std::uint32_t> left(_points.size());
    std::iota(left.begin(), left.end(), 0u);
    const auto least = std::max<std::size_t>(6, _points.size() / 80);
    std::vector<std::uint32_t> on;
    const auto gather = [&](const roof_t::plane_t &plane)
    {
      on.clear();
      for (const auto i : left)
      {
        if (std::abs(over(plane, _points[i])) < near_plane)
        {
          // What another plane goes through where they cross is not of it.
          if (!here[i] || std::hypot(here[i]->a - plane.a, here[i]->b - plane.b) < 0.35)
            on.push_back(i);
        }
      }
    };
    int misses = 0;
    while (_out.planes.size() < planes_most && left.size() >= least && misses < 3)
    {
      std::optional<roof_t::plane_t> best;
      std::size_t most = 0;
      const std::size_t step = std::max<std::size_t>(1, left.size() / 800);
      for (int go = 0; go < 60; ++go)
      {
        const auto &plane = here[left[random(std::uint32_t(left.size()))]];
        if (!plane)
          continue;
        std::size_t count = 0;
        for (std::size_t i = 0; i < left.size(); i += step)
          count += std::abs(over(*plane, _points[left[i]])) < near_plane;
        if (count > most)
        {
          most = count;
          best = plane;
        }
      }
      if (!best)
        break;
      auto plane = *best;
      for (int again = 0; again < 3; ++again)
      {
        gather(plane);
        sums_t sums;
        for (const auto i : on)
          sums.add(_points[i]);
        const auto better = sums.any();
        if (!better)
          break;
        plane = again == 2 ? straighten(*better, sums) : *better;
      }
      gather(plane);
      if (on.size() < least)
      {
        ++misses;
        continue;
      }
      _out.planes.push_back(plane);
      std::erase_if(left, [&](std::uint32_t i) { return std::abs(over(plane, _points[i])) < near_plane && (!here[i] || std::hypot(here[i]->a - plane.a, here[i]->b - plane.b) < 0.35); });
    }
  }

  [[nodiscard]] const float *costs(std::uint32_t point) const
  {
    return _costs.data() + std::size_t(point) * _out.planes.size();
  }

  [[nodiscard]] choice_t best(const std::array<double, planes_most> &sums) const
  {
    const auto least = std::min_element(sums.begin(), sums.begin() + std::ptrdiff_t(_out.planes.size()));
    return {int(least - sums.begin()), *least};
  }

  [[nodiscard]] choice_t best_of(std::span<const std::uint32_t> points) const
  {
    std::array<double, planes_most> sums{};
    for (const auto i : points)
    {
      for (std::size_t k = 0; k < _out.planes.size(); ++k)
        sums[k] += costs(i)[k];
    }
    return best(sums);
  }

  [[nodiscard]] double cost_of(const line_t &line, std::span<const std::uint32_t> points, std::size_t step) const
  {
    std::array<std::array<double, planes_most>, 2> sums{};
    std::array<std::size_t, 2> count{};
    for (std::size_t i = 0; i < points.size(); i += step)
    {
      const auto &p = _points[points[i]];
      const auto side = std::size_t(p.x * line.nx + p.y * line.ny > line.d);
      ++count[side];
      for (std::size_t k = 0; k < _out.planes.size(); ++k)
        sums[side][k] += costs(points[i])[k];
    }
    if (std::min(count[0], count[1]) * step < 4)
      return 1e300;
    return (best(sums[0]).cost + best(sums[1]).cost) * double(step);
  }

  // Where across a way it is best to cut: a step from one level to another is there.
  void best_step(direction_t way, std::span<const std::uint32_t> points, line_t &line, double &least)
  {
    const auto count = points.size();
    const auto planes = _out.planes.size();
    _along.clear();
    for (const auto i : points)
      _along.push_back({float(_points[i].x * way[0] + _points[i].y * way[1]), i});
    std::ranges::sort(_along);
    _before.assign(count, 0);
    std::array<double, planes_most> sums{};
    for (std::size_t i = 0; i < count; ++i)
    {
      for (std::size_t k = 0; k < planes; ++k)
        sums[k] += costs(_along[i].second)[k];
      _before[i] = best(sums).cost;
    }
    sums = {};
    for (std::size_t i = count - 1; i >= 4; --i)
    {
      for (std::size_t k = 0; k < planes; ++k)
        sums[k] += costs(_along[i].second)[k];
      if (count - i < 4)
        continue;
      const double cost = best(sums).cost + _before[i - 1];
      if (cost < least)
      {
        least = cost;
        line = {way[0], way[1], (_along[i].first + _along[i - 1].first) * 0.5};
      }
    }
  }

  // The cost of what it became.
  double cut(int node, const std::vector<std::uint32_t> &points, double cost, int depth)
  {
    const auto planes = _out.planes.size();
    if (cost < _worth || points.size() < 8 || planes < 2 || depth > 12 || _out.nodes.size() + 2 > nodes_most)
      return cost;
    // Where two planes meet is a ridge or a valley. Of those planes that some of the points are on.
    std::array<std::size_t, planes_most> on{};
    for (const auto i : points)
    {
      const auto *own = costs(i);
      const auto k = std::size_t(std::min_element(own, own + planes) - own);
      on[k] += own[k] < 0.3f;
    }
    struct found_t
    {
      double cost;
      line_t line;
    };
    std::vector<found_t> creases;
    const std::size_t step = std::max<std::size_t>(1, points.size() / 400);
    for (std::size_t j = 0; j < planes; ++j)
    {
      for (std::size_t k = 0; k < j; ++k)
      {
        if (on[j] < 3 || on[k] < 3)
          continue;
        const double nx = _out.planes[j].a - _out.planes[k].a;
        const double ny = _out.planes[j].b - _out.planes[k].b;
        const double length = std::hypot(nx, ny);
        if (length < 0.08)
          continue;
        const line_t line{nx / length, ny / length, (_out.planes[k].c - _out.planes[j].c) / length};
        if (const double all = cost_of(line, points, step); all < 1e300)
          creases.push_back({all, line});
      }
    }
    line_t line{};
    double least = 1e300;
    std::ranges::sort(creases, {}, &found_t::cost);
    for (std::size_t i = 0; i < std::min<std::size_t>(creases.size(), 4); ++i)
    {
      if (const double all = step == 1 ? creases[i].cost : cost_of(creases[i].line, points, 1); all < least)
      {
        least = all;
        line = creases[i].line;
      }
    }
    // A step has to be a good deal better, since there is nearly always one that helps.
    line_t stepped{};
    double steps = 1e300;
    for (const auto &way : _ways)
      best_step(way, points, stepped, steps);
    const bool crease = cost - least >= _worth;
    if (!crease || (cost - steps) > 1.35 * (cost - least) + _worth)
    {
      if (cost - steps < 1.5 * _worth)
        return cost;
      line = stepped;
    }

    std::array<std::vector<std::uint32_t>, 2> sides;
    for (const auto i : points)
      sides[std::size_t(_points[i].x * line.nx + _points[i].y * line.ny > line.d)].push_back(i);
    if (sides[0].empty() || sides[1].empty())
      return cost;
    const auto first = int(_out.nodes.size());
    double sum = 0;
    std::array<choice_t, 2> chosen{best_of(sides[0]), best_of(sides[1])};
    _out.nodes.push_back({.plane = chosen[0].plane});
    _out.nodes.push_back({.plane = chosen[1].plane});
    {
      auto &at = _out.nodes[std::size_t(node)];
      at.nx = line.nx, at.ny = line.ny, at.d = line.d;
      at.before = first;
      at.after = first + 1;
    }
    for (std::size_t side = 0; side < 2; ++side)
      sum += cut(first + int(side), sides[side], chosen[side].cost, depth + 1);
    // The same on both sides, after all.
    auto &at = _out.nodes[std::size_t(node)];
    const auto &a = _out.nodes[std::size_t(first)];
    const auto &b = _out.nodes[std::size_t(first) + 1];
    if (a.before < 0 && b.before < 0 && a.plane == b.plane)
    {
      at.plane = a.plane;
      at.before = at.after = -1;
    }
    return sum;
  }

  roof_t &_out;
  std::vector<roof_point_t> _points;
  std::vector<direction_t> _ways;
  std::vector<float> _costs; // of each point on each plane, 0 to 1
  std::vector<std::pair<float, std::uint32_t>> _along;
  std::vector<double> _before;
  double _worth = 0;
  std::uint32_t _seed = 1;
};
} // namespace

roof_t roof_t::fit(std::span<const std::vector<std::array<double, 2>>> rings, std::vector<roof_point_t> points)
{
  if (points.size() > points_most)
  {
    const std::size_t count = points.size();
    for (std::size_t i = 0; i < points_most; ++i)
      points[i] = points[i * count / points_most];
    points.resize(points_most);
  }
  auto heights = points;
  const auto nth = heights.begin() + std::ptrdiff_t(heights.size() * 7 / 10);
  std::ranges::nth_element(heights, nth, {}, &roof_point_t::z);
  const double level = nth->z;

  roof_t out;
  if (points.size() >= 8 && fitter_t(out, std::move(points), ways_of(rings)).run())
    return out;
  out.nodes = {{}};
  out.planes = {{0, 0, level}};
  out.high = level;
  return out;
}

int roof_t::part_at(double x, double y) const noexcept
{
  std::size_t at = 0;
  while (nodes[at].before >= 0)
    at = std::size_t(x * nodes[at].nx + y * nodes[at].ny > nodes[at].d ? nodes[at].after : nodes[at].before);
  return int(at);
}

double roof_t::height(int part, double x, double y) const noexcept
{
  const auto &node = nodes[std::size_t(part)];
  const auto &p = planes[std::size_t(node.plane)];
  const double z = p.a * x + p.b * y + p.c;
  return node.low < node.high ? std::clamp(z, node.low, node.high) : z;
}
} // namespace tessera
