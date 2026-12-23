#include "tessera/geometry.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <mapbox/earcut.hpp>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "shore.h"
#include "tessera/mvt.h"

// How earcut reads a point.
namespace mapbox::util
{
template <>
struct nth<0, tessera::mvt::point_t>
{
  static std::int32_t get(const tessera::mvt::point_t &p)
  {
    return p.x;
  }
};
template <>
struct nth<1, tessera::mvt::point_t>
{
  static std::int32_t get(const tessera::mvt::point_t &p)
  {
    return p.y;
  }
};
} // namespace mapbox::util

namespace tessera
{
namespace
{
using mvt::point_t;

// Adds how long it lived to a number, where there is one.
class timed_t
{
public:
  explicit timed_t(double *seconds)
    : _seconds(seconds)
  {
    if (_seconds)
      _start = std::chrono::steady_clock::now();
  }
  ~timed_t()
  {
    if (_seconds)
      *_seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - _start).count();
  }
  timed_t(const timed_t &) = delete;
  timed_t &operator=(const timed_t &) = delete;

private:
  double *_seconds;
  std::chrono::steady_clock::time_point _start;
};

// A style's filters against a layer, with every string looked at once: a feature's tags are numbers,
// and a road is held against some sixty filters.
class matcher_t
{
public:
  static constexpr std::uint32_t none = ~std::uint32_t(0);

  explicit matcher_t(const mvt::layer_t &layer)
    : _layer(layer)
    , _value_of(layer.keys.size(), none)
    , _kind_of(layer.values.size(), unknown)
  {
    for (std::size_t i = 0; i < layer.keys.size(); ++i)
      _same_key.push_back(_keys.try_emplace(layer.keys[i], std::uint32_t(i)).first->second);
    _level_key = key("admin_level");
  }

  // Filters are known by the order they were added in.
  void add(const filter_t &filter)
  {
    auto &made = _filters.emplace_back();
    made.any_kind = filter.kinds.empty();
    made.kind_key = key(filter.key);
    for (const auto &kind : filter.kinds)
    {
      const auto number = std::size_t(_kinds.try_emplace(kind, int(_kinds.size())).first->second);
      if (made.kinds.size() <= number)
        made.kinds.resize(number + 1);
      made.kinds[number] = 1;
    }
    for (const auto &[name, wanted] : filter.flags)
      made.flags.emplace_back(key(name), wanted);
    made.admin_level = filter.admin_level;
  }

  // The feature that is asked about from here on.
  void look_at(const mvt::feature_t &feature)
  {
    for (const auto key : _set)
      _value_of[key] = none;
    _set.clear();
    const auto tags = _layer.tags_of(feature);
    for (std::size_t i = 0; i + 1 < tags.size(); i += 2)
    {
      if (tags[i] >= _same_key.size() || tags[i + 1] >= _layer.values.size())
        continue;
      const auto key = _same_key[tags[i]];
      if (_value_of[key] != none)
        continue;
      _value_of[key] = tags[i + 1];
      _set.push_back(key);
    }
  }

  [[nodiscard]] bool matches(std::size_t index)
  {
    const auto &filter = _filters[index];
    if (!filter.any_kind)
    {
      const auto at = value(filter.kind_key);
      const int kind = at == none ? no_kind : kind_of(at);
      if (kind < 0 || std::size_t(kind) >= filter.kinds.size() || !filter.kinds[std::size_t(kind)])
        return false;
    }
    for (const auto &[key, wanted] : filter.flags)
    {
      const auto at = value(key);
      const auto *flag = at == none ? nullptr : std::get_if<bool>(&_layer.values[at]);
      if ((flag && *flag) != wanted)
        return false;
    }
    if (filter.admin_level != 0)
    {
      const auto at = value(_level_key);
      const auto *level = at == none ? nullptr : std::get_if<double>(&_layer.values[at]);
      if (!level || int(*level) != filter.admin_level)
        return false;
    }
    return true;
  }

private:
  static constexpr int unknown = -2;
  static constexpr int no_kind = -1;

  struct compiled_t
  {
    bool any_kind = false;
    std::uint32_t kind_key = none; // the tag that says the kind
    std::vector<char> kinds;       // by the number of a kind, whether it is one of them
    std::vector<std::pair<std::uint32_t, bool>> flags;
    int admin_level = 0;
  };

  [[nodiscard]] std::uint32_t key(std::string_view name) const
  {
    const auto it = _keys.find(name);
    return it == _keys.end() ? none : it->second;
  }
  [[nodiscard]] std::uint32_t value(std::uint32_t key) const
  {
    return key == none ? none : _value_of[key];
  }
  int kind_of(std::uint32_t value)
  {
    auto &kind = _kind_of[value];
    if (kind == unknown)
    {
      const auto *name = std::get_if<std::string_view>(&_layer.values[value]);
      const auto it = name ? _kinds.find(*name) : _kinds.end();
      kind = it == _kinds.end() ? no_kind : it->second;
    }
    return kind;
  }

  const mvt::layer_t &_layer;
  std::unordered_map<std::string_view, std::uint32_t> _keys;
  std::vector<std::uint32_t> _same_key;             // a key may be written twice: the first of its name
  std::unordered_map<std::string_view, int> _kinds; // the filters'
  std::vector<compiled_t> _filters;
  std::uint32_t _level_key = none;

  std::vector<std::uint32_t> _value_of; // the feature's, by key
  std::vector<std::uint32_t> _set;
  std::vector<int> _kind_of; // by value, once it has been asked for
};

// ---- cutting at the tile's sides. A side is an axis, where it is, and which way is in.
struct side_t
{
  std::int32_t point_t::*axis;
  std::int32_t at;
  int in; // 1 where larger is in, else -1

  [[nodiscard]] bool holds(const point_t &p) const noexcept
  {
    return (p.*axis - at) * in >= 0;
  }
  [[nodiscard]] point_t cross(const point_t &a, const point_t &b) const noexcept
  {
    const auto other = axis == &point_t::x ? &point_t::y : &point_t::x;
    const double part = double(at - a.*axis) / double(b.*axis - a.*axis);
    point_t out;
    out.*axis = at;
    out.*other = std::int32_t(std::lround(a.*other + part * (b.*other - a.*other)));
    return out;
  }
};

const std::array<side_t, 4> sides = {{{&point_t::x, 0, 1}, {&point_t::x, tile_units, -1}, {&point_t::y, 0, 1}, {&point_t::y, tile_units, -1}}};

bool in_tile(const point_t &p) noexcept
{
  return p.x >= 0 && p.y >= 0 && p.x <= tile_units && p.y <= tile_units;
}

// Room for so many more, without giving up that a vector grows by doubling.
template <typename T>
void make_room(std::vector<T> &values, std::size_t more)
{
  if (values.capacity() - values.size() < more)
    values.reserve(std::max(values.size() + more, values.capacity() * 2));
}

enum class cut_t : std::uint8_t
{
  all,
  some,
  none,
};

// What of `count` points at `start` of `from` is inside a side goes to the end of `out`, which may be
// the same list. Says how much that is.
cut_t cut_at(const std::vector<point_t> &from, std::size_t start, std::size_t count, const side_t &side, std::vector<point_t> &out)
{
  make_room(out, count * 2); // so that nothing moves below
  const auto ring = std::span(from).subspan(start, count);
  std::int32_t least = std::numeric_limits<std::int32_t>::max();
  std::int32_t most = std::numeric_limits<std::int32_t>::min();
  for (const auto &p : ring)
  {
    least = std::min(least, p.*side.axis);
    most = std::max(most, p.*side.axis);
  }
  if (side.in > 0 ? most < side.at : least > side.at)
    return cut_t::none;
  if (side.in > 0 ? least >= side.at : most <= side.at)
  {
    out.insert(out.end(), count, {});
    std::ranges::copy(ring, out.end() - std::ptrdiff_t(count));
    return cut_t::all;
  }
  const std::size_t first = out.size();
  const auto add = [&](const point_t &p)
  {
    if (out.size() == first || out.back() != p)
      out.push_back(p);
  };
  bool a_in = side.holds(ring[0]);
  for (std::size_t i = 0; i < count; ++i)
  {
    const auto &a = ring[i];
    const auto &b = ring[i + 1 == count ? 0 : i + 1];
    const bool b_in = side.holds(b);
    if (a_in)
      add(a);
    if (a_in != b_in)
      add(side.cross(a, b));
    a_in = b_in;
  }
  return cut_t::some;
}

// The pieces of a line that are in the tile.
void cut_line(std::span<const point_t> line, mvt::parts_t &pieces)
{
  pieces.keep(0);
  auto &points = pieces.points;
  std::size_t start = 0;
  const auto finish = [&]
  {
    if (points.size() - start >= 2)
      pieces.ends.push_back(std::uint32_t(points.size()));
    points.resize(pieces.start(pieces.size()));
    start = points.size();
  };
  bool open = false;
  for (std::size_t i = 0; i + 1 < line.size(); ++i)
  {
    point_t a = line[i];
    point_t b = line[i + 1];
    bool gone = false;
    bool ends = false;
    if (!in_tile(a) || !in_tile(b))
    {
      for (const auto &side : sides)
      {
        const bool a_in = side.holds(a);
        const bool b_in = side.holds(b);
        if (!a_in && !b_in)
        {
          gone = true;
          break;
        }
        if (a_in == b_in)
          continue;
        const point_t cut = side.cross(a, b);
        if (a_in)
        {
          b = cut;
          ends = true;
        }
        else
        {
          a = cut;
          open = false;
        }
      }
    }
    if (gone)
    {
      open = false;
      continue;
    }
    if (!open)
    {
      finish();
      points.push_back(a);
    }
    if (points.back() != b)
      points.push_back(b);
    open = !ends;
  }
  finish();
}

struct builder_t
{
  tile_mesh_t mesh;
  std::vector<std::vector<std::uint32_t>> fills;
  std::vector<std::vector<gpu::line_segment_t>> lines;
  mapbox::detail::Earcut<std::uint32_t> earcut;
  double *triangulating = nullptr;

  // The polygon at hand, an outer ring and its holes, and above it on the same stack the half of it
  // that is being looked at, and the half of that.
  mvt::parts_t rings;
  std::vector<std::span<const point_t>> views; // as earcut reads them
  std::vector<point_t> cut[2];

  // Whether the triangles have the area of the rings from `first` on, but for a thousandth of the
  // box they are in.
  [[nodiscard]] bool covered(std::size_t first, double box) const
  {
    double wanted = 0;
    for (std::size_t i = first; i < rings.size(); ++i)
    {
      const double area = std::abs(double(mvt::signed_area(rings[i])));
      wanted += i == first ? area : -area;
    }
    const auto *points = rings.points.data() + rings.start(first);
    double got = 0;
    for (std::size_t i = 0; i + 2 < earcut.indices.size(); i += 3)
    {
      const auto &a = points[earcut.indices[i]];
      const auto &b = points[earcut.indices[i + 1]];
      const auto &c = points[earcut.indices[i + 2]];
      got += std::abs(double(b.x - a.x) * (c.y - a.y) - double(c.x - a.x) * (b.y - a.y));
    }
    // Both are twice the area.
    return std::abs(got - wanted) <= box * 0.002;
  }

  bool triangulate(std::size_t first, double box)
  {
    const timed_t timed(triangulating);
    views.clear();
    for (std::size_t i = first; i < rings.size(); ++i)
      views.push_back(rings[i]);
    earcut(views);
    return covered(first, box);
  }

  // The rings from `first` on. The time earcut takes grows with the square of the points or worse,
  // and one wood with its clearings can be 170 000 points in 28 000 rings: minutes. So a large
  // polygon is halved until its parts are small. It can also fail on a ring that touches itself, as
  // one does along a cut, and leave most of it out without saying so. So what the triangles cover is
  // compared with what the rings do, and a part that is wrong is halved too, somewhere else than
  // before. `low` and `high` are the box that this part of it is in.
  void add_polygon(std::size_t shape, std::size_t first, point_t low = {0, 0}, point_t high = {tile_units, tile_units})
  {
    constexpr std::size_t most_points = 200;
    constexpr std::int32_t least_side = 32;
    const std::size_t start = rings.start(first);
    const std::size_t last = rings.size();
    const bool few = rings.points.size() - start <= most_points;
    const bool wide = high.x - low.x >= high.y - low.y;
    const auto axis = wide ? &point_t::x : &point_t::y;
    const bool divides = high.*axis - low.*axis > least_side;
    // What cannot be halved again is left as it came out.
    const bool good = (few || !divides) && triangulate(first, double(high.x - low.x) * (high.y - low.y));
    if (divides && !good)
    {
      const std::int32_t middle = (low.*axis + high.*axis) / 2;
      for (const int in : {-1, 1})
      {
        for (std::size_t i = first; i < last; ++i)
        {
          const auto left = cut_at(rings.points, rings.start(i), rings.ends[i] - rings.start(i), {axis, middle, in}, rings.points);
          if (left == cut_t::all)
            rings.ends.push_back(std::uint32_t(rings.points.size()));
          else if ((left == cut_t::none || !finish_ring()) && i == first)
            break; // nothing of the outer ring, so nothing of its holes
        }
        auto from = low;
        auto to = high;
        // Not `(in > 0 ? from : to).*axis`: GCC 13 writes that to a copy.
        if (in > 0)
          from.*axis = middle;
        else
          to.*axis = middle;
        if (rings.size() > last)
          add_polygon(shape, last, from, to);
        rings.keep(last);
      }
      return;
    }
    const auto base = std::uint32_t(mesh.vertices.size());
    const auto made = std::span<const point_t>(rings.points).subspan(start);
    make_room(mesh.vertices, made.size());
    for (const auto &p : made)
      mesh.vertices.push_back({std::int16_t(p.x), std::int16_t(p.y)});
    auto &fill = fills[shape];
    const std::size_t before = fill.size();
    make_room(fill, earcut.indices.size());
    fill.resize(before + earcut.indices.size());
    std::ranges::transform(earcut.indices, fill.begin() + std::ptrdiff_t(before), [base](std::uint32_t index) { return base + index; });
  }

  // The points above the last ring are one too, or are dropped when they enclose nothing.
  bool finish_ring()
  {
    const std::size_t start = rings.start(rings.size());
    const auto ring = std::span<const point_t>(rings.points).subspan(start);
    if (ring.size() >= 3 && mvt::signed_area(ring) != 0)
    {
      rings.ends.push_back(std::uint32_t(rings.points.size()));
      return true;
    }
    rings.points.resize(start);
    return false;
  }

  // What of a ring is in the tile, as another ring of the polygon at hand.
  bool add_ring(std::span<const point_t> ring)
  {
    if (std::ranges::all_of(ring, in_tile))
    {
      rings.points.insert(rings.points.end(), ring.begin(), ring.end());
    }
    else
    {
      cut[0].assign(ring.begin(), ring.end());
      for (const auto &side : sides)
      {
        cut[1].clear();
        if (!cut[0].empty())
          cut_at(cut[0], 0, cut[0].size(), side, cut[1]);
        std::swap(cut[0], cut[1]);
      }
      rings.points.insert(rings.points.end(), cut[0].begin(), cut[0].end());
    }
    return finish_ring();
  }

  // Polygons out of rings: an outer ring starts one, and the rings that go round the other way are
  // its holes. One with less than `least_area` is left out.
  void add_polygons(std::size_t shape, const mvt::parts_t &parts, float least_area)
  {
    rings.keep(0);
    bool outer_up = true;
    bool dropped = false;
    for (std::size_t i = 0; i < parts.size(); ++i)
    {
      const auto ring = parts[i];
      const auto area = mvt::signed_area(ring);
      if (area == 0)
        continue;
      // Some writers turn everything round; what the first ring does is what outer rings do.
      if (rings.size() == 0 && !dropped)
        outer_up = area > 0;
      if ((area > 0) == outer_up)
      {
        if (rings.size() > 0)
          add_polygon(shape, 0);
        rings.keep(0);
        dropped = false;
      }
      else if (dropped)
      {
        continue;
      }
      // An outer ring that is too small or all outside takes its holes with it.
      if (std::abs(double(area)) < 2.0 * least_area || !add_ring(ring))
        dropped = dropped || rings.size() == 0;
    }
    if (rings.size() > 0)
      add_polygon(shape, 0);
  }

  void add_outline(const mvt::parts_t &parts)
  {
    auto &out = mesh.outlines;
    bool outer_up = true;
    const auto before = out.rings.size();
    for (std::size_t i = 0; i < parts.size(); ++i)
    {
      const auto ring = parts[i];
      const auto area = mvt::signed_area(ring);
      if (ring.size() < 3 || area == 0)
        continue;
      if (out.rings.size() == before)
        outer_up = area > 0;
      else if ((area > 0) == outer_up)
        out.buildings.push_back(std::uint32_t(out.rings.size()));
      for (const auto &p : ring)
        out.corners.push_back({std::int16_t(std::clamp(p.x, -32768, 32767)), std::int16_t(std::clamp(p.y, -32768, 32767))});
      out.rings.push_back(std::uint32_t(out.corners.size()));
    }
    if (out.rings.size() > before)
      out.buildings.push_back(std::uint32_t(out.rings.size()));
  }

  // Of a polygon that was cut to its tile already, as the sea is, what goes along the tile's side is
  // no outline but the cut.
  void add_line(std::size_t shape, std::span<const point_t> line, bool outline)
  {
    double along = 0;
    for (std::size_t i = 0; i + 1 < line.size(); ++i)
    {
      const auto &a = line[i];
      const auto &b = line[i + 1];
      if (outline && ((a.x == b.x && (a.x == 0 || a.x == tile_units)) || (a.y == b.y && (a.y == 0 || a.y == tile_units))))
        continue;
      lines[shape].push_back({std::int16_t(a.x), std::int16_t(a.y), std::int16_t(b.x), std::int16_t(b.y), float(along)});
      along += std::hypot(b.x - a.x, b.y - a.y);
    }
  }
};

// `text` in capitals, in the alphabets that have them and in no other: the C library's towupper
// goes by a locale that a program may not have set.
std::string capitals_of(std::string_view text)
{
  std::string out;
  for (std::size_t i = 0; i < text.size(); ++i)
  {
    const auto lead = std::uint8_t(text[i]);
    if (lead < 0x80)
    {
      out.push_back(lead >= 'a' && lead <= 'z' ? char(lead - 32) : char(lead));
      continue;
    }
    if (lead < 0xc3 || lead > 0xd4 || i + 1 == text.size())
    {
      out.push_back(char(lead));
      continue;
    }
    unsigned code = (lead & 0x1fu) << 6 | (std::uint8_t(text[++i]) & 0x3fu);
    if (code == 0x259)
      code = 0x18f;
    else if (code == 0xff)
      code = 0x178;
    else if (code == 0x3ac)
      code = 0x386;
    else if (code >= 0x3ad && code <= 0x3af)
      code -= 37;
    else if (code == 0x3cc)
      code = 0x38c;
    else if (code == 0x3cd || code == 0x3ce)
      code -= 63;
    else if (code == 0x3c2)
      code = 0x3a3;
    else if ((code >= 0xe0 && code <= 0xfe && code != 0xf7) || (code >= 0x3b1 && code <= 0x3cb) || (code >= 0x430 && code <= 0x44f))
      code -= 32;
    else if (code >= 0x450 && code <= 0x45f)
      code -= 80;
    else if ((code >= 0x100 && code <= 0x137 && code != 0x131) || (code >= 0x14a && code <= 0x177) || (code >= 0x460 && code <= 0x481) || (code >= 0x48a && code <= 0x4bf) || (code >= 0x4d0 && code <= 0x52f))
      code &= ~1u;
    else if ((code >= 0x139 && code <= 0x148) || (code >= 0x179 && code <= 0x17e))
      code -= code % 2 == 0 ? 1 : 0;
    out.push_back(char(0xc0 | code >> 6));
    out.push_back(char(0x80 | (code & 0x3f)));
  }
  return out;
}

std::string name_of(const mvt::layer_t &layer, const mvt::feature_t &feature, const label_style_t &label, const std::string &language)
{
  if (!label.field.empty())
  {
    // A road with several numbers has one on each line.
    const auto value = layer.find(feature, label.field);
    const auto *text = std::get_if<std::string_view>(&value);
    return text ? std::string(text->substr(0, text->find('\n'))) : std::string();
  }
  for (const std::string_view key : {std::string_view(language), std::string_view("name")})
  {
    if (key.empty())
      continue;
    const auto value = layer.find(feature, key);
    if (const auto *text = std::get_if<std::string_view>(&value); text && !text->empty())
      return label.capitals ? capitals_of(*text) : std::string(*text);
  }
  return {};
}

bool same(const gpu::fill_vertex_t &a, const gpu::fill_vertex_t &b) noexcept
{
  return a.x == b.x && a.y == b.y;
}

// A street comes as a line from each crossing to the next, most too short for its name. Those of one
// name that meet end to end become one.
void join_lines(std::vector<tile_label_t> &labels)
{
  std::vector<tile_label_t> out;
  std::unordered_map<std::string, std::vector<std::size_t>> by_name;
  for (auto &label : labels)
  {
    if (label.points.size() < 2)
    {
      out.push_back(std::move(label));
      continue;
    }
    auto &others = by_name[std::to_string(label.style) + label.text];
    bool joined = true;
    while (joined)
    {
      joined = false;
      for (auto it = others.begin(); it != others.end(); ++it)
      {
        auto &other = out[*it].points;
        if (same(other.front(), label.points.front()) || same(other.back(), label.points.back()))
          std::ranges::reverse(other);
        if (same(other.front(), label.points.back()))
          std::swap(other, label.points);
        if (!same(other.back(), label.points.front()))
          continue;
        other.insert(other.end(), label.points.begin() + 1, label.points.end());
        label.points = std::move(other);
        // Its place is left empty rather than closed: the others are known by theirs.
        other.clear();
        others.erase(it);
        joined = true;
        break;
      }
    }
    others.push_back(out.size());
    out.push_back(std::move(label));
  }
  std::erase_if(out, [](const tile_label_t &label) { return label.points.empty(); });
  labels = std::move(out);
}
} // namespace

std::expected<tile_mesh_t, std::string> build_tile(std::span<const std::byte> bytes, const style_t &style, build_times_t *times)
{
  const auto into = [&](double build_times_t::*stage) { return times ? &(times->*stage) : nullptr; };
  auto layers = [&]
  {
    const timed_t timed(into(&build_times_t::read));
    return mvt::read(bytes);
  }();
  if (!layers)
    return std::unexpected(layers.error());
  builder_t out;
  const double triangulated = times ? times->triangulate : 0;
  out.triangulating = into(&build_times_t::triangulate);
  out.fills.resize(style.shapes.size());
  out.lines.resize(style.shapes.size());

  std::vector<std::size_t> shapes;
  std::vector<std::size_t> labels;
  mvt::parts_t parts;
  mvt::parts_t pieces;
  std::vector<point_t> outline;
  for (const auto &layer : *layers)
  {
    shapes.clear();
    labels.clear();
    matcher_t matcher(layer);
    for (std::size_t i = 0; i < style.shapes.size(); ++i)
    {
      if (style.shapes[i].filter.layer != layer.name)
        continue;
      shapes.push_back(i);
      matcher.add(style.shapes[i].filter);
    }
    for (std::size_t i = 0; i < style.labels.size(); ++i)
    {
      if (style.labels[i].filter.layer != layer.name)
        continue;
      labels.push_back(i);
      matcher.add(style.labels[i].filter);
    }
    const bool raised = !style.buildings.empty() && layer.name == style.buildings;
    if (shapes.empty() && labels.empty() && !raised)
      continue;

    for (const auto &feature : layer.features)
    {
      bool have = false;
      const auto read = [&]() -> std::expected<void, std::string>
      {
        if (std::exchange(have, true))
          return {};
        const timed_t timed(into(&build_times_t::read));
        if (auto ok = mvt::read_geometry(feature, parts); !ok)
          return ok;
        for (auto &p : parts.points)
        {
          p.x = std::int32_t(std::int64_t(p.x) * tile_units / layer.extent);
          p.y = std::int32_t(std::int64_t(p.y) * tile_units / layer.extent);
        }
        return {};
      };

      if (raised && feature.type == mvt::geometry_t::polygons)
      {
        if (auto ok = read(); !ok)
          return std::unexpected(ok.error());
        out.add_outline(parts);
      }
      matcher.look_at(feature);
      for (std::size_t n = 0; n < shapes.size(); ++n)
      {
        const auto i = shapes[n];
        const auto kind = style.shapes[i].kind;
        if (feature.type == mvt::geometry_t::points || (kind == shape_kind_t::fill && feature.type != mvt::geometry_t::polygons) || !matcher.matches(n))
          continue;
        if (auto ok = read(); !ok)
          return std::unexpected(ok.error());
        if (kind == shape_kind_t::fill)
        {
          const timed_t timed(into(&build_times_t::cut)); // and triangulating, which is taken off at the end
          out.add_polygons(i, parts, style.shapes[i].least_area);
          continue;
        }
        const timed_t timed(into(&build_times_t::lines));
        for (std::size_t part = 0; part < parts.size(); ++part)
        {
          auto line = parts[part];
          const bool closed = feature.type == mvt::geometry_t::polygons && !line.empty();
          const float least = style.shapes[i].least_area;
          if (closed && least > 0 && std::abs(double(mvt::signed_area(line))) < 2.0 * least)
            continue;
          if (closed)
          {
            outline.assign(line.begin(), line.end());
            outline.push_back(line.front());
            line = outline;
          }
          cut_line(line, pieces);
          for (std::size_t piece = 0; piece < pieces.size(); ++piece)
            out.add_line(i, pieces[piece], closed);
        }
      }

      for (std::size_t n = 0; n < labels.size(); ++n)
      {
        const auto i = labels[n];
        const auto &label = style.labels[i];
        if (label.along != (feature.type == mvt::geometry_t::lines) || !matcher.matches(shapes.size() + n))
          continue;
        const auto text = name_of(layer, feature, label, style.language);
        if (text.empty())
          continue;
        if (auto ok = read(); !ok)
          return std::unexpected(ok.error());
        const timed_t timed(into(&build_times_t::labels));
        const auto number = [&](std::string_view key)
        {
          const auto value = layer.find(feature, key);
          const auto *found = std::get_if<double>(&value);
          return found ? *found : 0.0;
        };
        const double population = number("population");
        const double area = number("way_area");
        const auto add = [&](std::span<const point_t> points)
        {
          auto &made = out.mesh.labels.emplace_back(tile_label_t{.style = std::uint16_t(i), .text = text, .points = {}, .population = population, .area = area});
          made.points.reserve(points.size());
          for (const auto &p : points)
            made.points.push_back({std::int16_t(p.x), std::int16_t(p.y)});
        };
        for (std::size_t part = 0; part < parts.size(); ++part)
        {
          if (label.along)
          {
            cut_line(parts[part], pieces);
            for (std::size_t piece = 0; piece < pieces.size(); ++piece)
              add(pieces[piece]);
          }
          // A point on a side is one tile's, not two.
          else if (const auto &p = parts[part].front(); p.x >= 0 && p.y >= 0 && p.x < tile_units && p.y < tile_units)
          {
            add(parts[part].first(1));
          }
        }
      }
    }
  }
  {
    const timed_t timed(into(&build_times_t::labels));
    join_lines(out.mesh.labels);
  }
  if (times)
    times->cut -= times->triangulate - triangulated;

  for (std::size_t i = 0; i < style.shapes.size(); ++i)
  {
    if (style.shapes[i].kind == shape_kind_t::fill)
    {
      out.mesh.shapes.push_back({std::uint32_t(out.mesh.indices.size()), std::uint32_t(out.fills[i].size())});
      out.mesh.indices.insert(out.mesh.indices.end(), out.fills[i].begin(), out.fills[i].end());
    }
    else
    {
      if (style.shapes[i].shore)
        measure_shores(out.lines[i]);
      out.mesh.shapes.push_back({std::uint32_t(out.mesh.segments.size()), std::uint32_t(out.lines[i].size())});
      out.mesh.segments.insert(out.mesh.segments.end(), out.lines[i].begin(), out.lines[i].end());
    }
  }
  return std::move(out.mesh);
}
} // namespace tessera
