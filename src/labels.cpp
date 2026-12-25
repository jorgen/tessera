#include "tessera/labels.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace tessera
{
namespace
{
struct box_t
{
  float left = 0;
  float top = 0;
  float right = 0;
  float bottom = 0;
  // The circle in it is what is taken, not the corners: a letter that can be turned any way. So two
  // streets have room for their names or have not, whichever way the map is turned.
  bool round = false;
};

bool overlap(const box_t &a, const box_t &b)
{
  if (a.round && b.round)
  {
    const float dx = (a.left + a.right - b.left - b.right) * 0.5f;
    const float dy = (a.top + a.bottom - b.top - b.bottom) * 0.5f;
    const float reach = (a.right - a.left + b.right - b.left) * 0.5f;
    return dx * dx + dy * dy < reach * reach;
  }
  return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

// The boxes taken so far, by the cells of a grid they touch.
class taken_t
{
public:
  taken_t(gpu::extent_t size, float cell)
    : _cell(cell)
    , _columns(int(float(size.width) / cell) + 1)
    , _rows(int(float(size.height) / cell) + 1)
    , _cells(std::size_t(_columns) * std::size_t(_rows), none)
  {
  }

  [[nodiscard]] bool free(const box_t &box) const
  {
    bool clear = true;
    each_cell(box,
              [&](std::size_t cell)
              {
                for (auto at = _cells[cell]; clear && at != none; at = _entries[at].next)
                  clear = !overlap(box, _entries[at].box);
              });
    return clear;
  }

  void take(const box_t &box)
  {
    each_cell(box,
              [&](std::size_t cell)
              {
                _entries.push_back({box, _cells[cell]});
                _cells[cell] = std::uint32_t(_entries.size() - 1);
              });
  }

private:
  static constexpr std::uint32_t none = ~std::uint32_t(0);
  // A box in one cell, and the one that came to that cell before it.
  struct entry_t
  {
    box_t box;
    std::uint32_t next = none;
  };

  template <typename Function>
  void each_cell(const box_t &box, Function &&function) const
  {
    const int left = std::clamp(int(box.left / _cell), 0, _columns - 1);
    const int right = std::clamp(int(box.right / _cell), 0, _columns - 1);
    const int top = std::clamp(int(box.top / _cell), 0, _rows - 1);
    const int bottom = std::clamp(int(box.bottom / _cell), 0, _rows - 1);
    for (int y = top; y <= bottom; ++y)
    {
      for (int x = left; x <= right; ++x)
        function(std::size_t(y) * std::size_t(_columns) + std::size_t(x));
    }
  }

  float _cell;
  int _columns;
  int _rows;
  std::vector<std::uint32_t> _cells; // the last entry of each
  std::vector<entry_t> _entries;
};

// A name that may be shown: its points are so many of all candidates' points.
struct candidate_t
{
  const tile_label_t *label = nullptr;
  const label_style_t *style = nullptr;
  std::uint32_t first_point = 0;
  std::uint32_t point_count = 0;
  // What goes first, but for the end of long names: the start of the text as a number, which orders
  // as the text does.
  std::uint64_t start = 0;
  // Of those along a line: which tile it is of, how long it is on the ground, and the first of its pins.
  std::uint32_t tile = 0;
  double length = 0;
  std::uint32_t pin = none;

  static constexpr std::uint32_t none = ~std::uint32_t(0);
};

// A place on a line that depends on the ground only: so far down one of its pieces.
struct spot_t
{
  std::size_t piece = 0;
  double part = 0;
};

// Where a name was in the picture before, on the line that is nearest to there now.
struct pin_t
{
  spot_t spot;
  std::uint32_t next = candidate_t::none; // of the same line
};

double length_of(const gpu::fill_vertex_t &a, const gpu::fill_vertex_t &b)
{
  return std::hypot(double(b.x) - a.x, double(b.y) - a.y);
}

double length_of(std::span<const gpu::fill_vertex_t> line)
{
  double out = 0;
  for (std::size_t i = 0; i + 1 < line.size(); ++i)
    out += length_of(line[i], line[i + 1]);
  return out;
}

// `distance` down a line, in its tile's units.
spot_t spot_at(std::span<const gpu::fill_vertex_t> line, double distance)
{
  std::size_t i = 0;
  for (; i + 2 < line.size(); ++i)
  {
    const double piece = length_of(line[i], line[i + 1]);
    if (distance <= piece)
      break;
    distance -= piece;
  }
  const double piece = length_of(line[i], line[i + 1]);
  return {i, piece > 0 ? std::clamp(distance / piece, 0.0, 1.0) : 0.0};
}

// The place on a line nearest to one, and how far that is.
std::pair<spot_t, double> nearest_on(std::span<const gpu::fill_vertex_t> line, pixel_t to)
{
  std::pair<spot_t, double> out{{}, 1e300};
  for (std::size_t i = 0; i + 1 < line.size(); ++i)
  {
    const double dx = double(line[i + 1].x) - line[i].x;
    const double dy = double(line[i + 1].y) - line[i].y;
    const double square = dx * dx + dy * dy;
    const double part = square > 0 ? std::clamp(((to.x - line[i].x) * dx + (to.y - line[i].y) * dy) / square, 0.0, 1.0) : 0.0;
    const double away = std::hypot(line[i].x + dx * part - to.x, line[i].y + dy * part - to.y);
    if (away < out.second)
      out = {{i, part}, away};
  }
  return out;
}

std::uint64_t start_of(std::string_view text)
{
  std::uint64_t out = 0;
  for (std::size_t i = 0; i < 8; ++i)
    out = out << 8 | (i < text.size() ? std::uint8_t(text[i]) : 0);
  return out;
}

struct pen_t
{
  float x = 0;
  float y = 0;
  float cos = 1;
  float sin = 0;
};

std::array<std::uint8_t, 4> to_bytes(const color_t &color)
{
  std::array<std::uint8_t, 4> out{};
  for (std::size_t i = 0; i < 4; ++i)
    out[i] = std::uint8_t(std::lround(std::clamp(color[i], 0.0f, 1.0f) * 255));
  return out;
}

struct placer_t
{
  const view_t &view;
  text_engine_t &text;
  std::span<const pixel_t> all_points;
  std::span<const double> all_away; // from the camera, as view_t::seen_t has it
  std::span<const label_tile_t> tiles;
  std::span<const pin_t> pins;
  taken_t taken;
  placed_labels_t out;
  std::vector<plate_t> edges, plates, dots;
  // Where each street's name is already, so that it is not repeated at every corner.
  struct written_t
  {
    pixel_t at;
    std::string_view text;
  };
  std::vector<written_t> written;
  std::vector<pen_t> pens;
  std::vector<box_t> boxes;
  std::vector<double> reached; // how far down its line each point is
  std::vector<std::string_view> lines;

  [[nodiscard]] std::span<const pixel_t> points_of(const candidate_t &candidate) const
  {
    return all_points.subspan(candidate.first_point, candidate.point_count);
  }

  // How far below the middle of a line of text its baseline is, in ems: half a capital's height.
  static constexpr float baseline = 0.35f;
  static constexpr float leading = 1.12f;

  // Letters are set apart only where they stand apart: from Hebrew on, scripts join them or put marks
  // on them.
  static float spacing_of(const label_style_t &style, std::string_view name)
  {
    return std::ranges::any_of(name, [](char c) { return std::uint8_t(c) >= 0xd6; }) ? 0.0f : style.spacing;
  }

  static plate_t segment(float x0, float x1, float y, float width, const color_t &color)
  {
    const auto unit = [](float v) { return std::int16_t(std::clamp(std::lround(v * plate_t::units), -32767L, 32767L)); };
    return {.line = {unit(x0), unit(y), unit(x1), unit(y)}, .width = width, .color = color};
  }

  // Puts a name in `lines`, which are of about the same length.
  void break_lines(std::string_view name, const label_style_t &style)
  {
    lines.clear();
    const auto width = [&](std::string_view part) { return text.shape(part, style.bold, style.italic).width; };
    const float all = width(name);
    if (style.wrap <= 0 || all <= style.wrap || name.find(' ') == std::string_view::npos)
    {
      lines.push_back(name);
      return;
    }
    const float wanted = all / std::ceil(all / style.wrap);
    std::size_t start = 0;
    std::size_t end = 0; // of the line so far
    for (std::size_t from = 0; from < name.size();)
    {
      const auto space = std::min(name.find(' ', from), name.size());
      // The word goes where it leaves the line closest to what is wanted.
      if (end > start && width(name.substr(start, space - start)) - wanted > wanted - width(name.substr(start, end - start)))
      {
        lines.push_back(name.substr(start, end - start));
        start = from;
      }
      end = space;
      from = space + 1;
    }
    lines.push_back(name.substr(start, end - start));
  }

  void write(const shaped_text_t &shaped, const label_style_t &style, float size, const color_t &around)
  {
    const float scale = size / float(text_engine_t::em_texels);
    const bool halo = around[3] > 0;
    const auto halo_color = to_bytes(around);
    const auto color = to_bytes(style.color);
    // The outlines of all of it first: one glyph's would cover part of the glyph before.
    const std::size_t first = out.glyphs.size();
    for (std::size_t i = 0; i < shaped.glyphs.size(); ++i)
    {
      const auto &from = shaped.glyphs[i];
      const auto &where = text.glyph(from.font, from.glyph);
      if (where.width == 0)
        continue;
      out.glyphs.push_back({.pen = {pens[i].x, pens[i].y},
                            .axis = {pens[i].cos * scale, pens[i].sin * scale},
                            .box = {float(where.left), float(where.top), float(where.width), float(where.height)},
                            .texels = {where.x, where.y, where.width, where.height},
                            .color = halo ? halo_color : color,
                            .grow = halo ? float(1.4 * view.scale) : 0.0f});
    }
    const std::size_t last = out.glyphs.size();
    for (std::size_t i = first; halo && i < last; ++i)
    {
      auto glyph = out.glyphs[i];
      glyph.color = color;
      glyph.grow = 0;
      out.glyphs.push_back(glyph);
    }
  }

  void at_point(const candidate_t &candidate, float size)
  {
    const auto &style = *candidate.style;
    const auto &at = points_of(candidate).front();
    const std::string_view name = candidate.label->text;
    const float x = float(at.x);
    const float dot = style.dot.at(view.zoom) * float(view.scale);
    const float pad = float(style.room * view.scale);
    // A name over its dot, or in the middle of its place.
    const auto bottom_of = [&](float tall) { return dot > 0 ? float(at.y) - dot * 0.5f + size * 0.1f : float(at.y) + tall * 0.5f; };
    const auto box_of = [&](float wide, float tall)
    {
      const float bottom = bottom_of(tall);
      return box_t{x - wide * 0.5f - pad, bottom - tall - pad, x + wide * 0.5f + pad, bottom + (dot > 0 ? dot : 0) + pad};
    };
    // Most are where another name is already, however short they are: no need to know how long.
    if (!taken.free(box_of(0, 1.2f * size)))
      return;
    break_lines(name, style);
    const float spacing = spacing_of(style, name);
    float widest = 0;
    for (const auto &line : lines)
    {
      const auto &shaped = text.shape(line, style.bold, style.italic);
      widest = std::max(widest, (shaped.width + spacing * (float(shaped.glyphs.size()) - 1)) * size);
    }
    const float tall = (1.2f + leading * float(lines.size() - 1)) * size;
    const float bottom = bottom_of(tall);
    const auto box = box_of(widest, tall);
    if (widest <= 0 || box.right < 0 || box.bottom < 0 || box.left > float(view.size.width) || box.top > float(view.size.height) || !taken.free(box))
      return;
    taken.take(box);
    if (dot > 0)
    {
      dots.push_back(segment(x, x, float(at.y), dot + float(2 * view.scale), style.halo));
      dots.push_back(segment(x, x, float(at.y), dot, style.color));
    }
    for (std::size_t i = 0; i < lines.size(); ++i)
      write_level(text.shape(lines[i], style.bold, style.italic), style, size, spacing, x, bottom - tall + (0.6f + leading * float(i)) * size);
    ++out.labels;
  }

  // On one line, with its middle there.
  void write_level(const shaped_text_t &shaped, const label_style_t &style, float size, float spacing, float x, float y)
  {
    const float left = x - (shaped.width + spacing * (float(shaped.glyphs.size()) - 1)) * size * 0.5f;
    pens.clear();
    for (std::size_t i = 0; i < shaped.glyphs.size(); ++i)
      pens.push_back({left + (shaped.glyphs[i].x + spacing * float(i)) * size, y + (baseline + shaped.glyphs[i].y) * size, 1, 0});
    // A shield is what makes its number stand out.
    write(shaped, style, size, style.plate[3] > 0 ? color_t{} : style.halo);
  }

  void shield(const candidate_t &candidate, const shaped_text_t &shaped, float size, spot_t spot)
  {
    const double down = distance_to(candidate, spot);
    const auto place = find(points_of(candidate), down);
    const pixel_t at{place.x, place.y};
    const auto &style = *candidate.style;
    const float x = float(at.x);
    const float y = float(at.y);
    const float height = size * 1.45f;
    const float half = std::max(shaped.width * size * 0.5f - size * 0.25f, 0.0f);
    const float pad = float(style.room * view.scale) + height * 0.5f;
    const box_t box{x - half - pad, y - pad, x + half + pad, y + pad};
    if (at.x < 0 || at.y < 0 || at.x > view.size.width || at.y > view.size.height || !taken.free(box))
      return;
    if (is_near(candidate.label->text, at, 320 * view.scale))
      return;
    written.push_back({at, candidate.label->text});
    pin(candidate, spot);
    taken.take(box);
    edges.push_back(segment(x - half, x + half, y, height + float(2 * view.scale), style.plate_edge));
    plates.push_back(segment(x - half, x + half, y, height, style.plate));
    write_level(shaped, style, size, 0, x, y);
    ++out.labels;
  }

  // How far down its line on the picture a place on the ground is. What is leant away gets smaller, so
  // half of a piece there is not half of it here.
  [[nodiscard]] double distance_to(const candidate_t &candidate, spot_t spot) const
  {
    const double from = all_away[candidate.first_point + spot.piece];
    const double to = all_away[candidate.first_point + spot.piece + 1];
    const double part = spot.part * to / (from + (to - from) * spot.part);
    return reached[spot.piece] + (reached[spot.piece + 1] - reached[spot.piece]) * part;
  }

  void pin(const candidate_t &candidate, spot_t spot)
  {
    const auto &[id, area, wrap] = tiles[candidate.tile].place;
    const auto &a = candidate.label->points[spot.piece];
    const auto &b = candidate.label->points[spot.piece + 1];
    const double size = std::exp2(-id.z) / tile_units;
    out.pinned.push_back({.text = candidate.label->text,
                          .at = {std::exp2(-id.z) * id.x + wrap + (a.x + (double(b.x) - a.x) * spot.part) * size, std::exp2(-id.z) * id.y + (a.y + (double(b.y) - a.y) * spot.part) * size},
                          .shield = candidate.style->plate[3] > 0});
  }

  // Those that were there before, or else new ones.
  void along_line(const candidate_t &candidate, float size, bool pinned)
  {
    const auto points = points_of(candidate);
    reached.assign(1, 0);
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
    {
      const double dx = points[i + 1].x - points[i].x;
      const double dy = points[i + 1].y - points[i].y;
      reached.push_back(reached.back() + std::sqrt(dx * dx + dy * dy));
    }
    const double length = reached.back();
    if (length < size)
      return;
    const auto &shaped = text.shape(candidate.label->text, candidate.style->bold, candidate.style->italic);
    if (candidate.style->plate[3] > 0)
    {
      each_spot(candidate, pinned, length / (160 * view.scale), [&](spot_t spot) { shield(candidate, shaped, size, spot); });
      return;
    }
    const float spacing = spacing_of(*candidate.style, candidate.label->text);
    const double width = (shaped.width + spacing * (float(shaped.glyphs.size()) - 1)) * size;
    if (shaped.glyphs.empty() || width + size > length)
      return;
    // Once in the middle, or as often as there is plenty of room.
    each_spot(candidate, pinned, length / (250 * view.scale + width), [&](spot_t spot) { try_along(candidate, shaped, size, spot, width, spacing); });
  }

  // The middle of a line, then the quarters, then the eighths, as long as there is `room` for so many
  // pieces. They are places on the ground, and more room only adds to them.
  template <typename Function>
  void each_spot(const candidate_t &candidate, bool pinned, double room, Function &&function) const
  {
    if (pinned)
    {
      for (auto i = candidate.pin; i != candidate_t::none; i = pins[i].next)
        function(pins[i].spot);
      return;
    }
    for (int pieces = 2; pieces == 2 || (pieces <= room && pieces <= 32); pieces *= 2)
    {
      for (int i = 1; i < pieces; i += 2)
        function(spot_at(candidate.label->points, candidate.length * i / pieces));
    }
  }

  // Where `distance` down the line is, and which way the line goes there.
  struct place_t
  {
    double x, y, dx, dy;
  };
  [[nodiscard]] place_t find(std::span<const pixel_t> points, double distance) const
  {
    // The first piece of the line that reaches so far, or its last.
    const auto end = std::ranges::lower_bound(reached.begin() + 1, reached.end() - 1, distance);
    const auto i = std::size_t(end - reached.begin()) - 1;
    const double length = reached[i + 1] - reached[i];
    if (length <= 0)
      return {points[i].x, points[i].y, 1, 0};
    const double dx = (points[i + 1].x - points[i].x) / length;
    const double dy = (points[i + 1].y - points[i].y) / length;
    return {points[i].x + dx * (distance - reached[i]), points[i].y + dy * (distance - reached[i]), dx, dy};
  }

  // Whether the same text is written already less than `least` from there.
  [[nodiscard]] bool is_near(std::string_view name, pixel_t at, double least) const
  {
    return std::ranges::any_of(written,
                               [&](const written_t &other)
                               {
                                 const double dx = other.at.x - at.x;
                                 const double dy = other.at.y - at.y;
                                 return dx * dx + dy * dy < least * least && other.text == name;
                               });
  }

  void try_along(const candidate_t &candidate, const shaped_text_t &shaped, float size, spot_t spot, double width, float spacing)
  {
    const auto points = points_of(candidate);
    // Near the end of its street a name moves in as far as it must.
    const double start = std::clamp(distance_to(candidate, spot) - width * 0.5, size * 0.5, reached.back() - width - size * 0.5);
    const auto middle = find(points, start + width * 0.5);
    if (middle.x < 0 || middle.y < 0 || middle.x > view.size.width || middle.y > view.size.height)
      return;
    if (is_near(candidate.label->text, {middle.x, middle.y}, 250 * view.scale))
      return;
    // Read from left to right, whichever way the street was drawn.
    const auto first = find(points, start);
    const auto last = find(points, start + width);
    const double turn = last.x < first.x ? -1 : 1;

    pens.clear();
    boxes.clear();
    std::optional<pixel_t> before;  // which way the last glyph went
    constexpr double bent = 0.8776; // the cosine of half a radian
    for (std::size_t i = 0; i < shaped.glyphs.size(); ++i)
    {
      const auto &glyph = shaped.glyphs[i];
      const double centre = (glyph.x + spacing * double(i) + glyph.advance * 0.5) * size;
      const auto place = find(points, turn > 0 ? start + centre : start + width - centre);
      const double dx = place.dx * turn;
      const double dy = place.dy * turn;
      // A name bent round a corner cannot be read.
      if (before && dx * before->x + dy * before->y < bent)
        return;
      before = pixel_t{dx, dy};
      const double back = glyph.advance * 0.5 * size;
      const double down = (baseline + glyph.y) * size;
      pens.push_back({float(place.x - dx * back - dy * down), float(place.y - dy * back + dx * down), float(dx), float(dy)});
      const float reach = float(size * 0.6 + view.scale);
      boxes.push_back({float(place.x) - reach, float(place.y) - reach, float(place.x) + reach, float(place.y) + reach, true});
    }
    if (!std::ranges::all_of(boxes, [&](const box_t &box) { return taken.free(box); }))
      return;
    for (const auto &box : boxes)
      taken.take(box);
    written.push_back({{middle.x, middle.y}, candidate.label->text});
    pin(candidate, spot);
    write(shaped, *candidate.style, size, candidate.style->halo);
    ++out.labels;
  }
};
} // namespace

placed_labels_t place_labels(const view_t &view, const style_t &style, std::span<const label_tile_t> tiles, text_engine_t &text, std::span<const pinned_t> before, const std::function<double(world_t)> &height)
{
  const bool level = view.pitch == 0 && !height;
  // The camera, in pixels of the level map from the center and up from it.
  const double camera = view_t::camera_heights * view.size.height;
  // Whether a hill is before a place: the way from there to the camera, looked at more closely where it
  // is nearer the ground.
  const auto hidden = [&](world_t at, double altitude)
  {
    if (!height || view.pitch == 0)
      return false;
    const double pixels = view.world_pixels();
    const double metre = view.metre_pixels();
    const double back = camera * std::sin(view.pitch);
    const world_t eye{view.center.x + back * std::sin(view.bearing) / pixels, view.center.y + back * std::cos(view.bearing) / pixels};
    const double up = view.ground + camera * std::cos(view.pitch) / metre;
    for (int i = 1; i <= 12; ++i)
    {
      const double t = i * i / 200.0;
      // The ground is drawn a little otherwise than it is known here.
      const double over = altitude + (up - altitude) * t + 4 / metre;
      if (height({at.x + (eye.x - at.x) * t, at.y + (eye.y - at.y) * t}) > over)
        return true;
    }
    return false;
  };
  std::vector<candidate_t> candidates;
  std::vector<pixel_t> points;
  std::vector<double> away;
  // The line each name of before is on now: of those with its text, the nearest to where it was.
  struct home_t
  {
    std::uint32_t candidate = candidate_t::none;
    spot_t spot;
    double distance = 0; // pixels
  };
  std::vector<home_t> homes(before.size(), home_t{.distance = 16 * view.scale});
  std::unordered_multimap<std::string_view, std::size_t> before_of;
  for (std::size_t i = 0; i < before.size(); ++i)
    before_of.emplace(before[i].text, i);
  const double margin = 200 * view.scale;
  for (std::uint32_t index = 0; index < tiles.size(); ++index)
  {
    const auto &tile = tiles[index];
    const auto &[id, area, wrap] = tile.place;
    // The part of the tile that is drawn, in its own units.
    const int levels = area.z - id.z;
    const double side = double(tile_units) / double(1 << levels);
    const double left = (area.x - (id.x << levels)) * side;
    const double top = (area.y - (id.y << levels)) * side;
    const double size = std::exp2(-id.z) / tile_units;
    // A tile's units to pixels: view_t::to_pixel, with what is the same for all of them done once.
    const auto corner = view.to_pixel({std::exp2(-id.z) * id.x + wrap, std::exp2(-id.z) * id.y});
    const double cos = std::cos(view.bearing) * size * view.world_pixels();
    const double sin = std::sin(view.bearing) * size * view.world_pixels();
    for (const auto &label : tile.labels)
    {
      const auto &look = style.labels[label.style];
      if (view.zoom < look.zoom_from || view.zoom >= look.zoom_to)
        continue;
      // The world is some 40 million metres across.
      if (look.least_size > 0 && std::sqrt(label.area) / 40075016.7 * 512 * std::exp2(view.zoom) < look.least_size)
        continue;
      if (!look.along)
      {
        const auto &p = label.points.front();
        if (p.x < left || p.y < top || p.x >= left + side || p.y >= top + side)
          continue;
      }
      const auto first = std::uint32_t(points.size());
      bool ahead = true; // of the camera, all of it
      pixel_t low{1e300, 1e300};
      pixel_t high{-1e300, -1e300};
      for (const auto &p : label.points)
      {
        pixel_t pixel{corner.x + p.x * cos - p.y * sin, corner.y + p.x * sin + p.y * cos};
        double depth = 1;
        if (!level)
        {
          const world_t world{std::exp2(-id.z) * id.x + wrap + p.x * size, std::exp2(-id.z) * id.y + p.y * size};
          const auto seen = view.project(world, height ? height(world) : 0.0);
          ahead = ahead && seen.away > 0.1;
          depth = seen.away;
          pixel = {seen.x, seen.y};
        }
        low = {std::min(low.x, pixel.x), std::min(low.y, pixel.y)};
        high = {std::max(high.x, pixel.x), std::max(high.y, pixel.y)};
        points.push_back(pixel);
        away.push_back(depth);
      }
      // A name at a point may reach in from outside; one along a line has its middle on the picture.
      const double reach = look.along ? 0 : margin;
      const auto middle = label.points[label.points.size() / 2];
      const world_t world{std::exp2(-id.z) * id.x + wrap + middle.x * size, std::exp2(-id.z) * id.y + middle.y * size};
      if (!ahead || high.x < -reach || high.y < -reach || low.x > view.size.width + reach || low.y > view.size.height + reach || (!level && hidden(world, height ? height(world) : 0.0)))
      {
        points.resize(first);
        away.resize(first);
        continue;
      }
      candidates.push_back({.label = &label, .style = &look, .first_point = first, .point_count = std::uint32_t(label.points.size()), .start = start_of(label.text), .tile = index});
      if (!look.along)
        continue;
      candidates.back().length = length_of(label.points);
      for (auto [at, end] = before_of.equal_range(label.text); at != end; ++at)
      {
        const auto &pinned = before[at->second];
        if (pinned.shield != (look.plate[3] > 0))
          continue;
        const auto [spot, distance] = nearest_on(label.points, {((pinned.at.x - wrap) * std::exp2(id.z) - id.x) * tile_units, ((pinned.at.y * std::exp2(id.z)) - id.y) * tile_units});
        const double pixels = distance * size * view.world_pixels();
        if (auto &home = homes[at->second]; pixels < home.distance)
          home = {std::uint32_t(candidates.size() - 1), spot, pixels};
      }
    }
  }
  std::vector<pin_t> pins;
  for (const auto &home : homes)
  {
    if (home.candidate == candidate_t::none)
      continue;
    auto &on = candidates[home.candidate];
    pins.push_back({home.spot, on.pin});
    on.pin = std::uint32_t(pins.size() - 1);
  }
  // The same names win from one frame to the next: nothing here depends on the view. Of a street in
  // pieces the longest goes first.
  const auto ground = [&](const candidate_t &a) { return std::ldexp(a.length, -int(tiles[a.tile].place.tile.z)); };
  std::ranges::stable_sort(candidates,
                           [&ground](const candidate_t &a, const candidate_t &b)
                           {
                             if (a.style->priority != b.style->priority)
                               return a.style->priority < b.style->priority;
                             if (a.label->population != b.label->population)
                               return a.label->population > b.label->population;
                             if (a.label->area != b.label->area)
                               return a.label->area > b.label->area;
                             if (a.start != b.start)
                               return a.start < b.start;
                             if (const int order = a.label->text.compare(b.label->text); order != 0)
                               return order < 0;
                             return ground(a) > ground(b);
                           });

  for (;;)
  {
    const auto generation = text.generation();
    placer_t placer{.view = view,
                    .text = text,
                    .all_points = points,
                    .all_away = away,
                    .tiles = tiles,
                    .pins = pins,
                    .taken = taken_t(view.size, float(64 * view.scale)),
                    .out = {},
                    .edges = {},
                    .plates = {},
                    .dots = {},
                    .written = {},
                    .pens = {},
                    .boxes = {},
                    .reached = {},
                    .lines = {}};
    // Of names of one look those that were there before go first, so that a new one never pushes them out.
    for (std::size_t from = 0, to = 0; from < candidates.size(); from = to)
    {
      const auto &look = *candidates[from].style;
      while (to < candidates.size() && candidates[to].style->priority == look.priority)
        ++to;
      for (const bool pinned : {true, false})
      {
        for (auto i = from; i < to; ++i)
        {
          const auto &candidate = candidates[i];
          const float size = candidate.style->size.at(view.zoom) * float(view.scale);
          if (candidate.style->along)
          {
            if (!pinned || candidate.pin != candidate_t::none)
              placer.along_line(candidate, size, pinned);
          }
          else if (!pinned)
            placer.at_point(candidate, size);
        }
      }
    }
    // The atlas was emptied on the way, so what was placed before that is somewhere else now. It has
    // room for far more than one picture shows, so the second time nothing is emptied.
    if (generation == text.generation())
    {
      // By look, so that each is one draw: the edges of all shields are under all of them.
      for (auto *list : {&placer.dots, &placer.edges, &placer.plates})
      {
        std::ranges::stable_sort(*list, [](const plate_t &a, const plate_t &b) { return std::tie(b.width, a.color) < std::tie(a.width, b.color); });
        placer.out.plates.insert(placer.out.plates.end(), list->begin(), list->end());
      }
      return std::move(placer.out);
    }
  }
}
} // namespace tessera
