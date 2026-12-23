#include "distance_field.h"

#include <algorithm>
#include <cmath>

namespace tessera
{
namespace
{
struct xy_t
{
  float x = 0;
  float y = 0;
};

// An outline's contours as line segments, in pixels, y up as FreeType has it.
struct flattener_t
{
  struct segment_t
  {
    xy_t a;
    xy_t b;
  };
  std::vector<segment_t> segments;
  xy_t at;

  static xy_t from(const FT_Vector *v)
  {
    return {float(v->x) / 64, float(v->y) / 64};
  }
  static flattener_t &self(void *user)
  {
    return *static_cast<flattener_t *>(user);
  }

  void line_to(xy_t to)
  {
    if (to.x != at.x || to.y != at.y)
      segments.push_back({at, to});
    at = to;
  }

  // A curve's lines are off it by an eighth of how far its control points are off a line, divided by
  // the square of how many they are. So many that this is a fiftieth of a pixel.
  template <typename Curve>
  void curve_to(float bend, Curve &&curve)
  {
    const int count = std::clamp(int(std::ceil(std::sqrt(bend * 6.25f))), 1, 32);
    for (int i = 1; i <= count; ++i)
      line_to(curve(float(i) / float(count)));
  }

  static int move(const FT_Vector *to, void *user)
  {
    self(user).at = from(to);
    return 0;
  }
  static int line(const FT_Vector *to, void *user)
  {
    self(user).line_to(from(to));
    return 0;
  }
  static int conic(const FT_Vector *control, const FT_Vector *to, void *user)
  {
    auto &me = self(user);
    const xy_t a = me.at;
    const xy_t b = from(control);
    const xy_t c = from(to);
    me.curve_to(2 * std::hypot(a.x - 2 * b.x + c.x, a.y - 2 * b.y + c.y),
                [&](float t)
                {
                  const float s = 1 - t;
                  return xy_t{s * s * a.x + 2 * s * t * b.x + t * t * c.x, s * s * a.y + 2 * s * t * b.y + t * t * c.y};
                });
    return 0;
  }
  static int cubic(const FT_Vector *control_1, const FT_Vector *control_2, const FT_Vector *to, void *user)
  {
    auto &me = self(user);
    const xy_t a = me.at;
    const xy_t b = from(control_1);
    const xy_t c = from(control_2);
    const xy_t d = from(to);
    const float bend = std::max(std::hypot(a.x - 2 * b.x + c.x, a.y - 2 * b.y + c.y), std::hypot(b.x - 2 * c.x + d.x, b.y - 2 * c.y + d.y));
    me.curve_to(6 * bend,
                [&](float t)
                {
                  const float s = 1 - t;
                  const float wa = s * s * s, wb = 3 * s * s * t, wc = 3 * s * t * t, wd = t * t * t;
                  return xy_t{wa * a.x + wb * b.x + wc * c.x + wd * d.x, wa * a.y + wb * b.y + wc * c.y + wd * d.y};
                });
    return 0;
  }
};
} // namespace

distance_field_t distance_field(const FT_Outline &outline, int spread)
{
  distance_field_t out;
  FT_BBox box;
  FT_Outline_Get_CBox(&outline, &box);
  const int left = int(box.xMin >> 6) - spread;
  const int top = int((box.yMax + 63) >> 6) + spread;
  const int width = int((box.xMax + 63) >> 6) + spread - left;
  const int height = top - (int(box.yMin >> 6) - spread);
  if (outline.n_points == 0 || width <= 2 * spread || height <= 2 * spread)
    return out;

  flattener_t flat;
  const FT_Outline_Funcs functions{flattener_t::move, flattener_t::line, flattener_t::conic, flattener_t::cubic, 0, 0};
  if (FT_Outline_Decompose(const_cast<FT_Outline *>(&outline), &functions, &flat) != 0)
    return out;

  const std::size_t count = std::size_t(width) * std::size_t(height);
  const float far = float(spread);
  std::vector<float> nearest(count, far * far); // squared
  std::vector<int> turns(count);                // how the winding number changes at a texel, from the left
  for (auto [a, b] : flat.segments)
  {
    // To texels, y down, with whole numbers in their middles.
    a = {a.x - float(left) - 0.5f, float(top) - a.y - 0.5f};
    b = {b.x - float(left) - 0.5f, float(top) - b.y - 0.5f};
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float by_length = 1 / (dx * dx + dy * dy);
    const int x0 = std::max(0, int(std::floor(std::min(a.x, b.x) - far)));
    const int x1 = std::min(width - 1, int(std::ceil(std::max(a.x, b.x) + far)));
    const int y0 = std::max(0, int(std::floor(std::min(a.y, b.y) - far)));
    const int y1 = std::min(height - 1, int(std::ceil(std::max(a.y, b.y) + far)));
    for (int y = y0; y <= y1; ++y)
    {
      float *row = nearest.data() + std::size_t(y) * std::size_t(width);
      const float py = float(y) - a.y;
      for (int x = x0; x <= x1; ++x)
      {
        const float px = float(x) - a.x;
        const float t = std::min(1.0f, std::max(0.0f, (px * dx + py * dy) * by_length));
        const float ex = px - t * dx;
        const float ey = py - t * dy;
        row[x] = std::min(row[x], ex * ex + ey * ey);
      }
      if ((a.y <= float(y)) != (b.y <= float(y)))
      {
        const float at = a.x + py * dx / dy;
        const int x = std::max(0, int(std::ceil(at)));
        if (x < width)
          turns[std::size_t(y) * std::size_t(width) + std::size_t(x)] += dy > 0 ? 1 : -1;
      }
    }
  }

  out.left = left;
  out.top = -top;
  out.width = width;
  out.height = height;
  out.texels.resize(count);
  for (std::size_t i = 0, winding_from = 0; winding_from < count; winding_from += std::size_t(width))
  {
    int winding = 0;
    for (int x = 0; x < width; ++x, ++i)
    {
      winding += turns[i];
      const int distance = int(std::sqrt(nearest[i]) / far * 128); // rounded down, as FreeType does
      out.texels[i] = std::uint8_t(winding != 0 ? 128 + std::min(distance, 127) : 128 - distance);
    }
  }
  return out;
}
} // namespace tessera
