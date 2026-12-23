#include "tessera/geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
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
using ring_t = std::vector<point_t>;

bool matches(const filter_t &filter, const mvt::layer_t &layer, const mvt::feature_t &feature)
{
  if (!filter.kinds.empty())
  {
    const auto kind = layer.find(feature, filter.key);
    const auto *name = std::get_if<std::string_view>(&kind);
    if (!name || std::ranges::find(filter.kinds, *name) == filter.kinds.end())
      return false;
  }
  for (const auto &[key, wanted] : filter.flags)
  {
    const auto value = layer.find(feature, key);
    const auto *flag = std::get_if<bool>(&value);
    if ((flag && *flag) != wanted)
      return false;
  }
  if (filter.admin_level != 0)
  {
    const auto value = layer.find(feature, "admin_level");
    const auto *level = std::get_if<double>(&value);
    if (!level || int(*level) != filter.admin_level)
      return false;
  }
  return true;
}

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

ring_t cut_at(ring_t ring, const side_t &side)
{
  if (std::ranges::all_of(ring, [&](const point_t &p) { return side.holds(p); }))
    return ring;
  ring_t out;
  const auto add = [&](const point_t &p)
  {
    if (out.empty() || out.back() != p)
      out.push_back(p);
  };
  for (std::size_t i = 0; i < ring.size(); ++i)
  {
    const auto &a = ring[i];
    const auto &b = ring[i + 1 == ring.size() ? 0 : i + 1];
    if (side.holds(a))
      add(a);
    if (side.holds(a) != side.holds(b))
      add(side.cross(a, b));
  }
  return out;
}

ring_t cut_ring(ring_t ring)
{
  for (const auto &side : sides)
    ring = cut_at(std::move(ring), side);
  return ring;
}

std::vector<ring_t> cut_line(const ring_t &line)
{
  std::vector<ring_t> parts;
  bool open = false;
  for (std::size_t i = 0; i + 1 < line.size(); ++i)
  {
    point_t a = line[i];
    point_t b = line[i + 1];
    bool gone = false;
    bool ends = false;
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
    if (gone)
    {
      open = false;
      continue;
    }
    if (!open)
      parts.push_back({a});
    if (parts.back().back() != b)
      parts.back().push_back(b);
    open = !ends;
  }
  std::erase_if(parts, [](const ring_t &part) { return part.size() < 2; });
  return parts;
}

struct builder_t
{
  tile_mesh_t mesh;
  std::vector<std::vector<std::uint32_t>> fills;
  std::vector<std::vector<gpu::line_segment_t>> lines;
  mapbox::detail::Earcut<std::uint32_t> earcut;

  // Whether the triangles have the area of the rings, but for a thousandth of the box they are in.
  [[nodiscard]] bool covered(const std::vector<ring_t> &rings, double box) const
  {
    double wanted = 0;
    std::vector<point_t> points;
    for (const auto &ring : rings)
    {
      const double area = std::abs(double(mvt::signed_area(ring)));
      wanted += &ring == &rings.front() ? area : -area;
      points.insert(points.end(), ring.begin(), ring.end());
    }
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

  // The time earcut takes grows with the square of the points or worse, and one wood with its
  // clearings can be 170 000 points in 28 000 rings: minutes. So a large polygon is halved until its
  // parts are small. It can also fail on a ring that touches itself, as one does along a cut, and
  // leave most of it out without saying so. So what the triangles cover is compared with what the
  // rings do, and a part that is wrong is halved too, somewhere else than before. `low` and `high`
  // are the box that this part of it is in.
  void add_polygon(std::size_t shape, const std::vector<ring_t> &rings, point_t low = {0, 0}, point_t high = {tile_units, tile_units})
  {
    constexpr std::size_t most_points = 500;
    constexpr std::int32_t least_side = 32;
    std::size_t points = 0;
    for (const auto &ring : rings)
      points += ring.size();
    const bool few = points <= most_points;
    if (few)
      earcut(rings);
    const bool wide = high.x - low.x >= high.y - low.y;
    const auto axis = wide ? &point_t::x : &point_t::y;
    const bool divides = high.*axis - low.*axis > least_side;
    if (divides && (!few || !covered(rings, double(high.x - low.x) * (high.y - low.y))))
    {
      const std::int32_t middle = (low.*axis + high.*axis) / 2;
      for (const int in : {-1, 1})
      {
        std::vector<ring_t> half;
        for (const auto &ring : rings)
        {
          auto cut = cut_at(ring, {axis, middle, in});
          if (cut.size() >= 3 && mvt::signed_area(cut) != 0)
            half.push_back(std::move(cut));
          else if (&ring == &rings.front())
            break; // nothing of the outer ring, so nothing of its holes
        }
        auto from = low;
        auto to = high;
        // Not `(in > 0 ? from : to).*axis`: GCC 13 writes that to a copy.
        if (in > 0)
          from.*axis = middle;
        else
          to.*axis = middle;
        if (!half.empty())
          add_polygon(shape, half, from, to);
      }
      return;
    }
    if (!few)
      earcut(rings);
    const auto base = std::uint32_t(mesh.vertices.size());
    for (const auto &ring : rings)
    {
      for (const auto &p : ring)
        mesh.vertices.push_back({std::int16_t(p.x), std::int16_t(p.y)});
    }
    for (const auto index : earcut.indices)
      fills[shape].push_back(base + index);
  }

  // Of a polygon that was cut to its tile already, as the sea is, what goes along the tile's side is
  // no outline but the cut.
  void add_line(std::size_t shape, const ring_t &line, bool outline)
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

// Polygons out of rings: an outer ring starts one, and the rings that go round the other way are its
// holes. One with less than `least_area` is left out.
template <typename Function>
void each_polygon(const std::vector<ring_t> &rings, float least_area, Function &&function)
{
  std::vector<ring_t> polygon;
  bool outer_up = true;
  bool dropped = false;
  for (const auto &ring : rings)
  {
    const auto area = mvt::signed_area(ring);
    if (area == 0)
      continue;
    // Some writers turn everything round; what the first ring does is what outer rings do.
    if (polygon.empty() && !dropped)
      outer_up = area > 0;
    if ((area > 0) == outer_up)
    {
      if (!polygon.empty())
        function(polygon);
      polygon.clear();
      dropped = false;
    }
    else if (dropped)
    {
      continue;
    }
    if (std::abs(double(area)) < 2.0 * least_area)
    {
      dropped = dropped || polygon.empty();
      continue;
    }
    auto cut = cut_ring(ring);
    if (cut.size() < 3 || mvt::signed_area(cut) == 0)
    {
      // An outer ring that is all outside takes its holes with it.
      dropped = dropped || polygon.empty();
      continue;
    }
    polygon.push_back(std::move(cut));
  }
  if (!polygon.empty())
    function(polygon);
}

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

std::expected<tile_mesh_t, std::string> build_tile(std::span<const std::byte> bytes, const style_t &style)
{
  auto layers = mvt::read(bytes);
  if (!layers)
    return std::unexpected(layers.error());
  builder_t out;
  out.fills.resize(style.shapes.size());
  out.lines.resize(style.shapes.size());

  std::vector<std::size_t> shapes;
  std::vector<std::size_t> labels;
  for (const auto &layer : *layers)
  {
    shapes.clear();
    labels.clear();
    for (std::size_t i = 0; i < style.shapes.size(); ++i)
    {
      if (style.shapes[i].filter.layer == layer.name)
        shapes.push_back(i);
    }
    for (std::size_t i = 0; i < style.labels.size(); ++i)
    {
      if (style.labels[i].filter.layer == layer.name)
        labels.push_back(i);
    }
    if (shapes.empty() && labels.empty())
      continue;

    for (const auto &feature : layer.features)
    {
      std::optional<std::vector<ring_t>> parts;
      const auto read = [&]() -> std::expected<void, std::string>
      {
        if (parts)
          return {};
        auto geometry = mvt::read_geometry(feature);
        if (!geometry)
          return std::unexpected(geometry.error());
        for (auto &part : *geometry)
        {
          for (auto &p : part)
          {
            p.x = std::int32_t(std::int64_t(p.x) * tile_units / layer.extent);
            p.y = std::int32_t(std::int64_t(p.y) * tile_units / layer.extent);
          }
        }
        parts = std::move(*geometry);
        return {};
      };

      for (const auto i : shapes)
      {
        const auto &shape = style.shapes[i];
        if (feature.type == mvt::geometry_t::points || (shape.kind == shape_kind_t::fill && feature.type != mvt::geometry_t::polygons) || !matches(shape.filter, layer, feature))
          continue;
        if (auto ok = read(); !ok)
          return std::unexpected(ok.error());
        if (shape.kind == shape_kind_t::fill)
        {
          each_polygon(*parts, shape.least_area, [&](const std::vector<ring_t> &polygon) { out.add_polygon(i, polygon); });
          continue;
        }
        for (const auto &part : *parts)
        {
          auto line = part;
          const bool outline = feature.type == mvt::geometry_t::polygons && !line.empty();
          if (outline && shape.least_area > 0 && std::abs(double(mvt::signed_area(line))) < 2.0 * shape.least_area)
            continue;
          if (outline)
            line.push_back(line.front());
          for (const auto &piece : cut_line(line))
            out.add_line(i, piece, outline);
        }
      }

      for (const auto i : labels)
      {
        const auto &label = style.labels[i];
        if (label.along != (feature.type == mvt::geometry_t::lines) || !matches(label.filter, layer, feature))
          continue;
        const auto text = name_of(layer, feature, label, style.language);
        if (text.empty())
          continue;
        if (auto ok = read(); !ok)
          return std::unexpected(ok.error());
        const auto number = [&](std::string_view key)
        {
          const auto value = layer.find(feature, key);
          const auto *found = std::get_if<double>(&value);
          return found ? *found : 0.0;
        };
        const double population = number("population");
        const double area = number("way_area");
        const auto add = [&](const ring_t &points)
        {
          tile_label_t made{.style = std::uint16_t(i), .text = text, .points = {}, .population = population, .area = area};
          for (const auto &p : points)
            made.points.push_back({std::int16_t(p.x), std::int16_t(p.y)});
          out.mesh.labels.push_back(std::move(made));
        };
        for (const auto &part : *parts)
        {
          if (label.along)
          {
            for (const auto &piece : cut_line(part))
              add(piece);
          }
          // A point on a side is one tile's, not two.
          else if (part.front().x >= 0 && part.front().y >= 0 && part.front().x < tile_units && part.front().y < tile_units)
          {
            add({part.front()});
          }
        }
      }
    }
  }
  join_lines(out.mesh.labels);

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
