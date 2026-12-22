#include "tessera/labels.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <string_view>
#include <tuple>
#include <unordered_map>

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
};

// The boxes taken so far, by the cells of a grid they touch.
class taken_t
{
public:
  taken_t(gpu::extent_t size, float cell)
    : _cell(cell)
    , _columns(int(float(size.width) / cell) + 1)
    , _rows(int(float(size.height) / cell) + 1)
    , _cells(std::size_t(_columns) * std::size_t(_rows))
  {
  }

  [[nodiscard]] bool free(const box_t &box) const
  {
    bool clear = true;
    each_cell(box,
              [&](std::size_t cell)
              {
                for (const auto index : _cells[cell])
                {
                  const auto &other = _boxes[index];
                  clear = clear && !(box.left < other.right && other.left < box.right && box.top < other.bottom && other.top < box.bottom);
                }
              });
    return clear;
  }

  void take(const box_t &box)
  {
    const auto index = std::uint32_t(_boxes.size());
    _boxes.push_back(box);
    each_cell(box, [&](std::size_t cell) { _cells[cell].push_back(index); });
  }

private:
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
  std::vector<std::vector<std::uint32_t>> _cells;
  std::vector<box_t> _boxes;
};

struct candidate_t
{
  const tile_label_t *label = nullptr;
  const label_style_t *style = nullptr;
  std::vector<pixel_t> points;
};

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
  taken_t taken;
  placed_labels_t out;
  // Where each street's name is already, so that it is not repeated at every corner.
  std::unordered_map<std::string_view, std::vector<pixel_t>> written;
  std::vector<pen_t> pens;

  // How far below the middle of a line of text its baseline is, in ems: half a capital's height.
  static constexpr float baseline = 0.35f;

  void write(const shaped_text_t &shaped, const label_style_t &style, float size)
  {
    const float scale = size / float(text_engine_t::em_texels);
    // The outlines of all of it first: one glyph's would cover part of the glyph before.
    for (const bool halo : {true, false})
    {
      if (halo && style.halo[3] <= 0)
        continue;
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
                              .color = to_bytes(halo ? style.halo : style.color),
                              .grow = halo ? float(1.4 * view.scale) : 0.0f});
      }
    }
    ++out.labels;
  }

  void at_point(const candidate_t &candidate, float size)
  {
    const auto &shaped = text.shape(candidate.label->text, candidate.style->bold);
    const auto [x, y] = candidate.points.front();
    const float half = shaped.width * size * 0.5f;
    const float pad = float(3 * view.scale);
    const box_t box{float(x) - half - pad, float(y) - size * 0.6f - pad, float(x) + half + pad, float(y) + size * 0.6f + pad};
    if (shaped.glyphs.empty() || box.right < 0 || box.bottom < 0 || box.left > float(view.size.width) || box.top > float(view.size.height) || !taken.free(box))
      return;
    taken.take(box);
    pens.clear();
    for (const auto &glyph : shaped.glyphs)
      pens.push_back({float(x) - half + glyph.x * size, float(y) + (baseline + glyph.y) * size, 1, 0});
    write(shaped, *candidate.style, size);
  }

  void along_line(const candidate_t &candidate, float size)
  {
    const auto &points = candidate.points;
    double length = 0;
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
      length += std::hypot(points[i + 1].x - points[i].x, points[i + 1].y - points[i].y);
    const auto &shaped = text.shape(candidate.label->text, candidate.style->bold);
    const double width = shaped.width * size;
    if (shaped.glyphs.empty() || width + size > length)
      return;
    // Once in the middle, or as often as there is plenty of room.
    const double apart = 350 * view.scale + width;
    const int times = std::max(1, int(length / apart));
    for (int i = 0; i < times; ++i)
      try_along(candidate, shaped, size, length * (i + 0.5) / times - width * 0.5, width);
  }

  void try_along(const candidate_t &candidate, const shaped_text_t &shaped, float size, double start, double width)
  {
    const auto &points = candidate.points;
    // Where `distance` down the line is, and which way the line goes there.
    struct place_t
    {
      double x, y, dx, dy;
    };
    const auto find = [&](double distance) -> place_t
    {
      for (std::size_t i = 0;; ++i)
      {
        const double dx = points[i + 1].x - points[i].x;
        const double dy = points[i + 1].y - points[i].y;
        const double length = std::hypot(dx, dy);
        if (length > 0 && (distance <= length || i + 2 == points.size()))
          return {points[i].x + dx * distance / length, points[i].y + dy * distance / length, dx / length, dy / length};
        if (i + 2 == points.size())
          return {points[i].x, points[i].y, 1, 0};
        distance -= length;
      }
    };
    const auto middle = find(start + width * 0.5);
    if (middle.x < 0 || middle.y < 0 || middle.x > view.size.width || middle.y > view.size.height)
      return;
    auto &others = written[candidate.label->text];
    if (std::ranges::any_of(others, [&](const pixel_t &other) { return std::hypot(other.x - middle.x, other.y - middle.y) < 250 * view.scale; }))
      return;
    // Read from left to right, whichever way the street was drawn.
    const auto first = find(start);
    const auto last = find(start + width);
    const double turn = last.x < first.x ? -1 : 1;

    pens.clear();
    std::vector<box_t> boxes;
    std::optional<double> before;
    for (const auto &glyph : shaped.glyphs)
    {
      const double centre = (glyph.x + glyph.advance * 0.5) * size;
      const auto place = find(turn > 0 ? start + centre : start + width - centre);
      const double dx = place.dx * turn;
      const double dy = place.dy * turn;
      const double angle = std::atan2(dy, dx);
      // A name bent round a corner cannot be read.
      if (before && std::abs(std::remainder(angle - *before, 2 * std::numbers::pi)) > 0.5)
        return;
      before = angle;
      const double back = glyph.advance * 0.5 * size;
      const double down = (baseline + glyph.y) * size;
      pens.push_back({float(place.x - dx * back - dy * down), float(place.y - dy * back + dx * down), float(dx), float(dy)});
      const float reach = float(size * 0.6 + view.scale);
      boxes.push_back({float(place.x) - reach, float(place.y) - reach, float(place.x) + reach, float(place.y) + reach});
    }
    if (!std::ranges::all_of(boxes, [&](const box_t &box) { return taken.free(box); }))
      return;
    for (const auto &box : boxes)
      taken.take(box);
    others.push_back({middle.x, middle.y});
    write(shaped, *candidate.style, size);
  }
};
} // namespace

placed_labels_t place_labels(const view_t &view, const style_t &style, std::span<const label_tile_t> tiles, text_engine_t &text)
{
  std::vector<candidate_t> candidates;
  for (const auto &tile : tiles)
  {
    const auto &[id, area, wrap] = tile.place;
    // The part of the tile that is drawn, in its own units.
    const int levels = area.z - id.z;
    const double side = double(tile_units) / double(1 << levels);
    const double left = (area.x - (id.x << levels)) * side;
    const double top = (area.y - (id.y << levels)) * side;
    const double size = std::exp2(-id.z) / tile_units;
    const world_t corner{std::exp2(-id.z) * id.x + wrap, std::exp2(-id.z) * id.y};
    for (const auto &label : tile.labels)
    {
      const auto &look = style.labels[label.style];
      if (view.zoom < look.zoom_from || view.zoom >= look.zoom_to)
        continue;
      if (!look.along)
      {
        const auto &p = label.points.front();
        if (p.x < left || p.y < top || p.x >= left + side || p.y >= top + side)
          continue;
      }
      candidate_t candidate{&label, &look, {}};
      candidate.points.reserve(label.points.size());
      bool near = false;
      const double margin = 200 * view.scale;
      for (const auto &p : label.points)
      {
        const auto pixel = view.to_pixel({corner.x + p.x * size, corner.y + p.y * size});
        near = near || look.along || (pixel.x > -margin && pixel.y > -margin && pixel.x < view.size.width + margin && pixel.y < view.size.height + margin);
        candidate.points.push_back(pixel);
      }
      if (near)
        candidates.push_back(std::move(candidate));
    }
  }
  // The same names win from one frame to the next: nothing here depends on the view.
  std::ranges::stable_sort(candidates,
                           [](const candidate_t &a, const candidate_t &b)
                           {
                             return std::tuple(a.style->priority, -a.label->population, std::string_view(a.label->text)) < std::tuple(b.style->priority, -b.label->population, std::string_view(b.label->text));
                           });

  for (;;)
  {
    const auto generation = text.generation();
    placer_t placer{.view = view, .text = text, .taken = taken_t(view.size, float(64 * view.scale)), .out = {}, .written = {}, .pens = {}};
    for (const auto &candidate : candidates)
    {
      const float size = candidate.style->size.at(view.zoom) * float(view.scale);
      if (candidate.style->along)
        placer.along_line(candidate, size);
      else
        placer.at_point(candidate, size);
    }
    // The atlas was emptied on the way, so what was placed before that is somewhere else now. It has
    // room for far more than one picture shows, so the second time nothing is emptied.
    if (generation == text.generation())
      return std::move(placer.out);
  }
}
} // namespace tessera
