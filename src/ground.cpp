#include "ground.h"

#include <algorithm>
#include <cmath>

namespace tessera
{
namespace
{
// What is nearer than the first is not drawn, nor what is further than the second. A mountain between
// the camera and the middle may be near.
constexpr double nearest = 0.02;
constexpr double furthest = 12;
// How much larger the near side of a picture is seen than the far one.
constexpr double strip = 1.6;
// The part of a strip over which the next takes over, as in the shader.
constexpr double fading = 0.87;
// Of all pictures together. A target has four samples and a depth for each pixel.
constexpr double pixels_most = 14e6;
constexpr int side_most = 8192;
constexpr int step = 128;

struct strip_t
{
  double from, to;
  double top = 1e300; // from the middle of the view, in its pixels on level ground
  double bottom = -1e300;
  double half = 0; // as wide to either side
  double fine = 1; // pixels of the picture for one of the view
};
} // namespace

std::vector<ground_picture_t> ground_pictures(const view_t &view, const height_range_t &heights)
{
  const double lean = std::sin(view.pitch);
  const double flat = std::cos(view.pitch);
  const double camera = view_t::camera_heights * view.size.height;
  const double metre = view.metre_pixels();
  const double half_height = view.size.height * 0.5;
  // A camera inside a mountain sees no ground, but this has to end.
  const double highest = camera * flat * 0.9;
  const double low = std::min((heights.low - view.ground) * metre, highest);
  const double high = std::min((heights.high - view.ground) * metre, highest);
  // Of ground `up` pixels above the center's, where the picture's row `y` from its middle sees it.
  const auto away_at = [&](double up, double y) { return std::clamp((1 - up / (flat * camera)) / (1 + y * lean / (flat * camera)), 0.05, furthest); };
  const double least = std::min(away_at(low, half_height), away_at(high, half_height));
  const double most = std::max({away_at(low, -half_height), away_at(high, -half_height), least * 1.0001});

  const int count = std::clamp(int(std::ceil(std::log(most / least) / std::log(strip))), 1, 4);
  const double ratio = std::pow(most / least, 1.0 / count);
  std::vector<strip_t> strips;
  double pixels = 0;
  for (int i = 0; i < count; ++i)
  {
    const double begins = least * std::pow(ratio, i);
    strip_t part{.from = i > 0 ? begins * fading : begins * 0.99, .to = i + 1 < count ? begins * ratio : most * 1.01};
    const auto add = [&](double up, double away)
    {
      const double y = lean > 1e-6 ? std::clamp((((1 - away) * camera - up * flat) / lean * flat - up * lean) / away, -half_height, half_height) : half_height;
      for (const double row : {y, lean > 1e-6 ? y : -y})
      {
        const double down = (row * away + up * lean) / flat;
        part.top = std::min(part.top, down);
        part.bottom = std::max(part.bottom, down);
      }
      part.half = std::max(part.half, away * view.size.width * 0.5);
    };
    for (const double up : {low, high})
    {
      const double from = std::max(part.from, away_at(up, half_height));
      const double to = std::min(part.to, away_at(up, -half_height));
      if (from > to)
        continue;
      add(up, from);
      add(up, to);
    }
    // Where the strip ends at the picture's edge on ground of a height between those.
    for (const double y : {half_height, -half_height})
    {
      for (const double away : {part.from, part.to})
      {
        const double up = flat * camera * (1 - away * (1 + y * lean / (flat * camera)));
        if (up > low && up < high)
          add(up, away);
      }
    }
    if (part.half == 0)
      continue;
    part.fine = 1 / part.from;
    pixels += 2 * part.half * (part.bottom - part.top) * part.fine * part.fine;
    strips.push_back(part);
  }

  const double coarser = std::min(1.0, std::sqrt(pixels_most / std::max(pixels, 1.0)));
  auto above = view;
  above.pitch = 0;
  above.ground = 0;
  std::vector<ground_picture_t> out;
  for (const auto &part : strips)
  {
    double fine = part.fine * coarser;
    // A pixel more on each side, for what is between two.
    fine = std::min({fine, (side_most - 2) / (2 * part.half), (side_most - 2) / std::max(part.bottom - part.top, 1.0)});
    auto &made = out.emplace_back(ground_picture_t{.view = above, .from = part.from, .to = part.to});
    made.view.center = above.to_world({view.size.width * 0.5, half_height + (part.top + part.bottom) * 0.5});
    made.view.scale = view.scale * fine;
    const auto whole = [](double v) { return std::clamp(int(std::ceil((v + 2) / step)) * step, step, side_most); };
    made.view.size = {whole(2 * part.half * fine), whole((part.bottom - part.top) * fine)};
  }
  return out;
}

std::array<float, 16> clip_matrix(const view_t &view, const placed_tile_t &tile)
{
  const double size = std::exp2(-tile.id.z);
  const double pixels = view.world_pixels();
  const double unit = size * pixels / tile_units;
  const double c = std::cos(view.bearing);
  const double s = std::sin(view.bearing);
  const double lean = std::sin(view.pitch);
  const double flat = std::cos(view.pitch);
  const double camera = view_t::camera_heights * view.size.height;
  constexpr double depth = furthest / (furthest - nearest);
  std::array<float, 16> out{};
  // Of pixels to the right and down the level map and up from it; `one` for a place, 0 for a way.
  const auto column = [&](int i, double right, double down, double up, double one)
  {
    const double away = one - (down * lean + up * flat) / camera;
    out[std::size_t(i * 4)] = float(right * 2 / view.size.width);
    out[std::size_t(i * 4 + 1)] = float((down * flat - up * lean) * 2 / view.size.height);
    out[std::size_t(i * 4 + 2)] = float(away * depth - one * depth * nearest);
    out[std::size_t(i * 4 + 3)] = float(away);
  };
  const double dx = (tile.id.x * size + tile.wrap - view.center.x) * pixels;
  const double dy = (tile.id.y * size - view.center.y) * pixels;
  column(0, unit * c, unit * s, 0, 0);
  column(1, -unit * s, unit * c, 0, 0);
  column(2, 0, 0, view.metre_pixels(), 0);
  column(3, dx * c - dy * s, dx * s + dy * c, -view.ground * view.metre_pixels(), 1);
  return out;
}

tile_sight_t sight_of(const view_t &view, const placed_tile_t &tile, const height_range_t &heights)
{
  const auto m = clip_matrix(view, tile);
  // Out of the picture is what is all outside one of its sides.
  int outside[6]{};
  tile_sight_t out{.seen = true, .from = 1e300, .to = -1e300};
  for (int i = 0; i < 8; ++i)
  {
    const double p[] = {i & 1 ? double(tile_units) : 0.0, i & 2 ? double(tile_units) : 0.0, i & 4 ? heights.high : heights.low, 1};
    double at[4]{};
    for (std::size_t row = 0; row < 4; ++row)
    {
      for (std::size_t column = 0; column < 4; ++column)
        at[row] += double(m[column * 4 + row]) * p[column];
    }
    const double w = at[3];
    outside[0] += at[0] < -w;
    outside[1] += at[0] > w;
    outside[2] += at[1] < -w;
    outside[3] += at[1] > w;
    outside[4] += at[2] < 0;
    outside[5] += at[2] > w;
    out.from = std::min(out.from, w);
    out.to = std::max(out.to, w);
  }
  out.seen = std::ranges::find(outside, 8) == std::end(outside);
  return out;
}

std::vector<placed_tile_t> cover_ground(const view_t &view, int depth, const height_range_t &heights)
{
  std::vector<placed_tile_t> out;
  if (view.size.width <= 0 || view.size.height <= 0)
    return out;
  const auto visit = [&](auto &&self, const placed_tile_t &tile) -> void
  {
    if (!sight_of(view, tile, heights).seen)
      return;
    if (tile.id.z >= depth)
    {
      out.push_back(tile);
      return;
    }
    for (int i = 0; i < 4; ++i)
      self(self, {tile.id.child(i), tile.wrap});
  };
  // How many worlds are beside each other: as far as can be seen, to either side.
  const double reach = furthest * std::hypot(view.size.width, view_t::camera_heights * view.size.height) / view.world_pixels();
  for (int wrap = int(std::floor(view.center.x - reach)); wrap <= int(std::floor(view.center.x + reach)); ++wrap)
    visit(visit, {{}, wrap});
  const double size = std::exp2(-depth);
  std::ranges::stable_sort(out, {},
                           [&](const placed_tile_t &tile)
                           {
                             const double dx = (tile.id.x + 0.5) * size + tile.wrap - view.center.x;
                             const double dy = (tile.id.y + 0.5) * size - view.center.y;
                             return dx * dx + dy * dy;
                           });
  return out;
}
} // namespace tessera
