#include "roof.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <optional>
#include <utility>

namespace tessera
{
namespace
{
// A point so far over or under a plane, metres, is not of it at all.
constexpr double reach = 0.4;
constexpr double near_plane = 0.15;
constexpr std::size_t points_most = 5000;
constexpr std::size_t planes_most = 16;
constexpr std::size_t nodes_most = 511;
constexpr std::size_t lines_most = 40;
// Steeper than some 70 degrees is a wall.
constexpr double steepest = 2.8;

// The points of a part end some way before it does, and it may go on so much higher or lower, metres.
constexpr double beyond = 0.6;

// What an edge between two planes costs for each metre of it, in square metres of roof that would fit no plane:
// where they meet, and as much more as one is a metre over the other there.
constexpr double edge_cost = 0.3;
constexpr double step_cost = 1.0;
// A step that goes as no wall does is hardly ever one.
constexpr double odd_cost = 2;

using direction_t = std::array<double, 2>;

struct line_t
{
  double nx;
  double ny;
  double d;
  int first = -1; // the planes that meet there, if it is where two do
  int second = -1;
  double weight = 0;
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
  fitter_t(roof_t &out, std::span<const std::vector<std::array<double, 2>>> rings, std::vector<roof_point_t> points, std::vector<direction_t> ways)
    : _out(out)
    , _rings(rings)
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
    if (!spread())
      return false;
    // What was chosen has fewer edges than there were cuts. So once more, with those alone.
    for (int round = 0; round < 3; ++round)
    {
      if (round > 0)
      {
        for (std::size_t i = 0; i < _label.size(); ++i)
        {
          if (_label[i] != outside)
            _label[i] = _out.nodes[std::size_t(_part[i])].plane;
        }
      }
      find_changes();
      divide();
      if (choose() > 0.65)
        return false;
    }
    finish();
    return true;
  }

private:
  // Where the plane of one square is not that of the next.
  struct change_t
  {
    double x;
    double y;
    int first;
    int second;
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

  [[nodiscard]] double gap(int a, int b, double x, double y) const
  {
    const auto &p = _out.planes[std::size_t(a)];
    const auto &q = _out.planes[std::size_t(b)];
    return std::abs((p.a - q.a) * x + (p.b - q.b) * y + p.c - q.c);
  }

  // The plan as squares, each of the plane that fits the points in it and next to it.
  bool spread()
  {
    double right = -1e9, bottom = -1e9;
    _left = _top = 1e9;
    for (const auto &p : _rings.front())
    {
      _left = std::min(_left, p[0]), right = std::max(right, p[0]);
      _top = std::min(_top, p[1]), bottom = std::max(bottom, p[1]);
    }
    const double wide = right - _left, high = bottom - _top;
    _square = std::max({0.4, std::max(wide, high) / 110, 1.1 * std::sqrt(wide * high / double(_points.size()))});
    _columns = int(wide / _square) + 1;
    _rows = int(high / _square) + 1;
    const auto count = std::size_t(_columns) * std::size_t(_rows);
    _label.assign(count, outside);
    std::vector<double> cuts;
    std::size_t inside = 0;
    for (int y = 0; y < _rows; ++y)
    {
      const double at = _top + (y + 0.5) * _square;
      cuts.clear();
      for (const auto &ring : _rings)
      {
        for (std::size_t i = 0; i < ring.size(); ++i)
        {
          const auto &a = ring[i];
          const auto &b = ring[(i + 1) % ring.size()];
          if ((a[1] > at) != (b[1] > at))
            cuts.push_back(a[0] + (b[0] - a[0]) * (at - a[1]) / (b[1] - a[1]));
        }
      }
      std::ranges::sort(cuts);
      for (std::size_t i = 0; i + 1 < cuts.size(); i += 2)
      {
        for (int x = std::max(0, int(std::ceil((cuts[i] - _left) / _square - 0.5))); x < _columns && middle_x(x) < cuts[i + 1]; ++x)
        {
          _label[std::size_t(y * _columns + x)] = unknown;
          ++inside;
        }
      }
    }
    if (inside < 4)
      return false;
    _area = double(inside) * _square * _square;

    const auto planes = _out.planes.size();
    std::vector<float> sums(count * planes);
    std::vector<std::uint16_t> have(count);
    for (std::size_t i = 0; i < _points.size(); ++i)
    {
      const int x = std::clamp(int((_points[i].x - _left) / _square), 0, _columns - 1);
      const int y = std::clamp(int((_points[i].y - _top) / _square), 0, _rows - 1);
      const auto at = std::size_t(y * _columns + x);
      ++have[at];
      for (std::size_t k = 0; k < planes; ++k)
        sums[at * planes + k] += costs(std::uint32_t(i))[k];
    }
    std::vector<float> round(planes);
    for (int y = 0; y < _rows; ++y)
    {
      for (int x = 0; x < _columns; ++x)
      {
        const auto at = std::size_t(y * _columns + x);
        if (_label[at] == outside)
          continue;
        std::ranges::fill(round, 0.0f);
        float n = 0;
        for (int v = std::max(y - 1, 0); v <= std::min(y + 1, _rows - 1); ++v)
        {
          for (int u = std::max(x - 1, 0); u <= std::min(x + 1, _columns - 1); ++u)
          {
            const auto from = std::size_t(v * _columns + u);
            const float weight = from == at ? 2.0f : 1.0f;
            n += weight * have[from];
            for (std::size_t k = 0; k < planes; ++k)
              round[k] += weight * sums[from * planes + k];
          }
        }
        const auto least = std::ranges::min_element(round);
        if (n > 0 && *least < 0.5f * n)
          _label[at] = int(least - round.begin());
      }
    }
    // What fits none, as under a tree or beside a step, is as what is next to it.
    std::vector<std::pair<std::size_t, int>> next;
    do
    {
      next.clear();
      each_pair(
        [&](std::size_t a, std::size_t b, int, int, bool)
        {
          if (_label[a] == unknown && _label[b] >= 0)
            next.push_back({a, _label[b]});
          else if (_label[b] == unknown && _label[a] >= 0)
            next.push_back({b, _label[a]});
        });
      for (const auto &[at, label] : next)
        _label[at] = label;
    } while (!next.empty());

    return true;
  }

  void find_changes()
  {
    _changes.clear();
    each_pair(
      [&](std::size_t a, std::size_t b, int x, int y, bool down)
      {
        if (_label[a] >= 0 && _label[b] >= 0 && _label[a] != _label[b])
          _changes.push_back({_left + (x + (down ? 0.5 : 1.0)) * _square, _top + (y + (down ? 1.0 : 0.5)) * _square, std::min(_label[a], _label[b]), std::max(_label[a], _label[b])});
      });
  }

  [[nodiscard]] double middle_x(int column) const
  {
    return _left + (column + 0.5) * _square;
  }
  [[nodiscard]] double middle_y(int row) const
  {
    return _top + (row + 0.5) * _square;
  }

  // Of squares side by side that are both in the building; `down` if the second is under the first.
  void each_pair(const auto &call) const
  {
    for (int y = 0; y < _rows; ++y)
    {
      for (int x = 0; x < _columns; ++x)
      {
        const auto at = std::size_t(y * _columns + x);
        if (_label[at] == outside)
          continue;
        if (x + 1 < _columns && _label[at + 1] != outside)
          call(at, at + 1, x, y, false);
        if (y + 1 < _rows && _label[at + std::size_t(_columns)] != outside)
          call(at, at + std::size_t(_columns), x, y, true);
      }
    }
  }

  // The sides of squares along a line are longer than it is.
  [[nodiscard]] double length_of(std::size_t sides, double nx, double ny) const
  {
    return double(sides) * _square / (std::abs(nx) + std::abs(ny));
  }

  // Where across a way those changes are: midway between the last points of one plane and the first of the other.
  [[nodiscard]] double place_of(direction_t way, std::span<const std::pair<double, const change_t *>> changes, double close) const
  {
    double middle = 0, from = 1e9, to = -1e9;
    std::array<std::array<int, planes_most>, planes_most> times{};
    int first = 0, second = 0;
    for (const auto &[d, change] : changes)
    {
      middle += d / double(changes.size());
      const double along = change->y * way[0] - change->x * way[1];
      from = std::min(from, along), to = std::max(to, along);
      if (++times[std::size_t(change->first)][std::size_t(change->second)] > times[std::size_t(first)][std::size_t(second)])
        first = change->first, second = change->second;
    }
    std::vector<std::pair<double, double>> points; // how much better the first plane is there
    for (std::size_t i = 0; i < _points.size(); ++i)
    {
      const double d = _points[i].x * way[0] + _points[i].y * way[1];
      const double along = _points[i].y * way[0] - _points[i].x * way[1];
      if (std::abs(d - middle) < 2 * close && along > from - _square && along < to + _square)
        points.push_back({d, costs(std::uint32_t(i))[second] - costs(std::uint32_t(i))[first]});
    }
    std::ranges::sort(points);
    double sum = 0, least = 0, most = 0, low = middle, high = middle;
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
    {
      sum += points[i].second;
      const double between = (points[i].first + points[i + 1].first) / 2;
      if (sum > most)
        most = sum, high = between;
      if (sum < least)
        least = sum, low = between;
    }
    if (!points.empty())
      sum += points.back().second;
    // With the first plane before the second, or after it.
    return 2 * most - sum >= sum - 2 * least ? high : low;
  }

  // The lines that some of the changes from one plane to another are on.
  std::vector<line_t> lines() const
  {
    std::vector<line_t> out;
    const double close = std::max(0.6, _square * 1.2);
    const auto planes = int(_out.planes.size());
    for (int k = 0; k < planes; ++k)
    {
      for (int j = 0; j < k; ++j)
      {
        const auto &p = _out.planes[std::size_t(k)];
        const auto &q = _out.planes[std::size_t(j)];
        const double nx = p.a - q.a, ny = p.b - q.b;
        const double length = std::hypot(nx, ny);
        if (length < 0.08)
          continue;
        line_t line{nx / length, ny / length, (q.c - p.c) / length, j, k};
        std::size_t on = 0;
        for (const auto &change : _changes)
          on += change.first == j && change.second == k && std::abs(change.x * line.nx + change.y * line.ny - line.d) < close;
        line.weight = length_of(on, line.nx, line.ny);
        if (line.weight > 1)
          out.push_back(line);
      }
    }
    // A step is where many changes are at the same place across the way of a wall.
    std::vector<std::pair<double, const change_t *>> at;
    for (const auto &way : _ways)
    {
      at.clear();
      for (const auto &change : _changes)
      {
        if (gap(change.first, change.second, change.x, change.y) > 0.25)
          at.push_back({change.x * way[0] + change.y * way[1], &change});
      }
      std::ranges::sort(at);
      while (true)
      {
        std::size_t from = 0, best = 0, most = 0;
        for (std::size_t to = 0; to < at.size(); ++to)
        {
          while (at[to].first - at[from].first > close)
            ++from;
          if (to - from + 1 > most)
            most = to - from + 1, best = from;
        }
        const double weight = length_of(most, way[0], way[1]);
        if (weight < 1.6)
          break;
        const auto begin = at.begin() + std::ptrdiff_t(best), end = begin + std::ptrdiff_t(most);
        out.push_back({way[0], way[1], place_of(way, {begin, end}, close), -1, -1, weight});
        at.erase(begin, end);
      }
    }
    std::ranges::sort(out, std::ranges::greater{}, &line_t::weight);
    if (out.size() > lines_most)
      out.resize(lines_most);
    return out;
  }

  // Cuts the plan by those lines, each only in the parts where there is a change along it.
  void divide()
  {
    _out.nodes.assign(1, {});
    std::vector<int> part(_label.size());
    std::vector<int> of_change(_changes.size());
    const double close = std::max(0.6, _square * 1.2);
    std::vector<std::size_t> on;
    std::vector<std::array<int, 2>> squares;
    for (const auto &line : lines())
    {
      const auto count = _out.nodes.size();
      const auto over = [&](double x, double y) { return x * line.nx + y * line.ny > line.d; };
      on.assign(count, 0);
      squares.assign(count, {});
      for (std::size_t i = 0; i < _changes.size(); ++i)
      {
        const auto &change = _changes[i];
        if (std::abs(change.x * line.nx + change.y * line.ny - line.d) < close && (line.first < 0 || (change.first == line.first && change.second == line.second)))
          ++on[std::size_t(of_change[i])];
      }
      for (int y = 0; y < _rows; ++y)
      {
        for (int x = 0; x < _columns; ++x)
        {
          const auto at = std::size_t(y * _columns + x);
          if (_label[at] != outside)
            ++squares[std::size_t(part[at])][over(middle_x(x), middle_y(y))];
        }
      }
      std::vector<int> before(count, -1);
      for (std::size_t i = 0; i < count && _out.nodes.size() + 2 <= nodes_most; ++i)
      {
        if (_out.nodes[i].before >= 0 || length_of(on[i], line.nx, line.ny) < 0.8 || std::min(squares[i][0], squares[i][1]) < 2)
          continue;
        before[i] = int(_out.nodes.size());
        _out.nodes.push_back({});
        _out.nodes.push_back({});
        auto &node = _out.nodes[i];
        node.nx = line.nx, node.ny = line.ny, node.d = line.d;
        node.before = before[i];
        node.after = before[i] + 1;
      }
      for (std::size_t i = 0; i < _changes.size(); ++i)
      {
        if (const int to = before[std::size_t(of_change[i])]; to >= 0)
          of_change[i] = to + over(_changes[i].x, _changes[i].y);
      }
      for (std::size_t at = 0; at < part.size(); ++at)
      {
        if (const int to = before[std::size_t(part[at])]; to >= 0)
          part[at] = to + over(middle_x(int(at % std::size_t(_columns))), middle_y(int(at / std::size_t(_columns))));
      }
    }
    _part = std::move(part);
  }

  // The line that has those two parts on its two sides.
  [[nodiscard]] const roof_t::node_t &between(double ax, double ay, double bx, double by) const
  {
    std::size_t at = 0;
    while (true)
    {
      const auto &node = _out.nodes[at];
      const bool a = ax * node.nx + ay * node.ny > node.d;
      const bool b = bx * node.nx + by * node.ny > node.d;
      if (a != b || node.before < 0)
        return node;
      at = std::size_t(a ? node.after : node.before);
    }
  }

  struct border_t
  {
    int other;
    std::vector<std::array<double, 3>> places; // and how much of it is there, metres
    bool odd = false;
  };

  [[nodiscard]] double cost_between(const border_t &border, int a, int b) const
  {
    if (a == b)
      return 0;
    double sum = 0;
    for (const auto &[x, y, length] : border.places)
    {
      const double step = std::min(gap(a, b, x, y), 1.0);
      sum += length * (edge_cost + step_cost * step * (border.odd ? odd_cost : 1));
    }
    return sum;
  }

  // The plane of each part, so that the points fit and the edges are few and short. Says how much of the roof
  // is not explained by them, of 1.
  double choose()
  {
    const auto count = _out.nodes.size();
    const auto planes = _out.planes.size();
    const double each = _area / double(_points.size());
    std::vector<double> own(count * planes);
    for (std::size_t i = 0; i < _points.size(); ++i)
    {
      const auto at = std::size_t(_out.part_at(_points[i].x, _points[i].y));
      for (std::size_t k = 0; k < planes; ++k)
        own[at * planes + k] += each * costs(std::uint32_t(i))[k];
    }
    std::vector<std::vector<border_t>> borders(count);
    each_pair(
      [&](std::size_t a, std::size_t b, int x, int y, bool down)
      {
        if (_part[a] == _part[b])
          return;
        const double ax = middle_x(x), ay = middle_y(y);
        const double bx = ax + (down ? 0 : _square), by = ay + (down ? _square : 0);
        const auto &line = between(ax, ay, bx, by);
        const double length = _square / (std::abs(line.nx) + std::abs(line.ny));
        // On the line itself, or the planes that meet there would seem to be a step apart.
        const double off = ((ax + bx) * line.nx + (ay + by) * line.ny) / 2 - line.d;
        const double px = (ax + bx) / 2 - off * line.nx, py = (ay + by) / 2 - off * line.ny;
        const bool odd = std::ranges::none_of(_ways, [&](const direction_t &way) { return std::abs(way[0] * line.nx + way[1] * line.ny) > 0.996; });
        for (const auto &[from, to] : {std::pair{_part[a], _part[b]}, {_part[b], _part[a]}})
        {
          auto &all = borders[std::size_t(from)];
          auto it = std::ranges::find(all, to, &border_t::other);
          if (it == all.end())
            it = all.insert(all.end(), {to, {}, odd});
          it->places.push_back({px, py, length});
        }
      });
    for (std::size_t i = 0; i < count; ++i)
      _out.nodes[i].plane = int(std::min_element(own.begin() + std::ptrdiff_t(i * planes), own.begin() + std::ptrdiff_t((i + 1) * planes)) - own.begin() - std::ptrdiff_t(i * planes));

    // One part after another gets the plane that is best with those round it; then all that hang together
    // and have the same.
    std::vector<int> group(count);
    std::vector<int> all;
    std::vector<char> tried(planes);
    const auto improve = [&](const std::vector<int> &parts, int id)
    {
      const int now = _out.nodes[std::size_t(parts.front())].plane;
      std::ranges::fill(tried, char(0));
      tried[std::size_t(now)] = 1;
      int best = now;
      double most = 1e-6;
      const auto attempt = [&](int plane)
      {
        if (std::exchange(tried[std::size_t(plane)], char(1)))
          return;
        double less = 0;
        for (const int i : parts)
        {
          less += own[std::size_t(i) * planes + std::size_t(now)] - own[std::size_t(i) * planes + std::size_t(plane)];
          for (const auto &border : borders[std::size_t(i)])
          {
            if (group[std::size_t(border.other)] != id)
              less += cost_between(border, now, _out.nodes[std::size_t(border.other)].plane) - cost_between(border, plane, _out.nodes[std::size_t(border.other)].plane);
          }
        }
        if (less > most)
          most = less, best = plane;
      };
      for (const int i : parts)
      {
        for (const auto &border : borders[std::size_t(i)])
          attempt(_out.nodes[std::size_t(border.other)].plane);
      }
      if (parts.size() == 1)
      {
        for (std::size_t k = 0; k < planes; ++k)
          attempt(int(k));
      }
      for (const int i : parts)
        _out.nodes[std::size_t(i)].plane = best;
      return best != now;
    };
    for (int round = 0; round < 12; ++round)
    {
      bool changed = false;
      for (std::size_t i = 0; i < count; ++i)
        group[i] = int(i);
      for (std::size_t i = 0; i < count; ++i)
      {
        if (_out.nodes[i].before < 0)
          changed |= improve({int(i)}, int(i));
      }
      gather_groups(borders, group);
      std::vector<std::vector<int>> parts(count);
      for (std::size_t i = 0; i < count; ++i)
      {
        if (_out.nodes[i].before < 0)
          parts[std::size_t(group[i])].push_back(int(i));
      }
      for (std::size_t i = 0; i < count; ++i)
      {
        if (!parts[i].empty())
          changed |= improve(parts[i], int(i));
      }
      if (!changed)
        break;
    }
    gather_groups(borders, group);
    _group = std::move(group);
    double sum = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
      if (_out.nodes[i].before < 0)
        sum += own[i * planes + std::size_t(_out.nodes[i].plane)];
    }
    return sum / _area;
  }

  // Parts of one plane that are next to each other get one number.
  void gather_groups(const std::vector<std::vector<border_t>> &borders, std::vector<int> &group) const
  {
    std::ranges::fill(group, -1);
    std::vector<int> open;
    for (std::size_t i = 0; i < group.size(); ++i)
    {
      if (group[i] >= 0 || _out.nodes[i].before >= 0)
        continue;
      group[i] = int(i);
      open.assign({int(i)});
      while (!open.empty())
      {
        const auto at = std::size_t(open.back());
        open.pop_back();
        for (const auto &border : borders[at])
        {
          if (group[std::size_t(border.other)] < 0 && _out.nodes[std::size_t(border.other)].plane == _out.nodes[at].plane)
          {
            group[std::size_t(border.other)] = int(i);
            open.push_back(border.other);
          }
        }
      }
    }
  }

  // How high each goes, and no cut where both sides are the same after all.
  void finish()
  {
    std::vector<std::vector<float>> heights(_out.nodes.size());
    for (const auto &p : _points)
    {
      const auto part = std::size_t(_out.part_at(p.x, p.y));
      if (std::abs(over(_out.planes[std::size_t(_out.nodes[part].plane)], p)) < reach)
        heights[std::size_t(_group[part])].push_back(p.z);
    }
    _out.high = -1e9;
    for (auto &z : heights)
      std::ranges::sort(z);
    for (std::size_t i = 0; i < heights.size(); ++i)
    {
      if (_out.nodes[i].before >= 0)
        continue;
      const auto &z = heights[std::size_t(_group[i])];
      if (z.empty())
        continue;
      _out.nodes[i].low = z[z.size() / 50] - beyond;
      _out.nodes[i].high = z[z.size() - 1 - z.size() / 50] + beyond;
      _out.high = std::max(_out.high, _out.nodes[i].high);
    }
    // The nodes under a node are all after it.
    for (std::size_t i = _out.nodes.size(); i-- > 0;)
    {
      auto &node = _out.nodes[i];
      if (node.before < 0)
        continue;
      const auto &a = _out.nodes[std::size_t(node.before)];
      const auto &b = _out.nodes[std::size_t(node.after)];
      if (a.before < 0 && b.before < 0 && _group[std::size_t(node.before)] == _group[std::size_t(node.after)])
      {
        _group[i] = _group[std::size_t(node.before)];
        node = {.plane = a.plane, .low = a.low, .high = a.high};
      }
    }
  }

  static constexpr int outside = -2;
  static constexpr int unknown = -1;

  roof_t &_out;
  std::span<const std::vector<std::array<double, 2>>> _rings;
  std::vector<roof_point_t> _points;
  std::vector<direction_t> _ways;
  std::vector<float> _costs; // of each point on each plane, 0 to 1
  double _left = 0, _top = 0; // of the squares, and how large each is
  double _square = 0;
  int _columns = 0, _rows = 0;
  double _area = 0;
  std::vector<int> _label; // the plane of each square
  std::vector<change_t> _changes;
  std::vector<int> _part; // the node each square is in
  std::vector<int> _group; // of nodes that are one piece of a plane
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
  if (!rings.empty() && points.size() >= 8 && fitter_t(out, rings, std::move(points), ways_of(rings)).run())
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
