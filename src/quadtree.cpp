#include "tessera/quadtree.h"

#include <algorithm>
#include <cmath>

namespace tessera
{
namespace
{
struct box_t
{
  double left = 1e300;
  double top = 1e300;
  double right = -1e300;
  double bottom = -1e300;

  void add(double x, double y) noexcept
  {
    left = std::min(left, x);
    top = std::min(top, y);
    right = std::max(right, x);
    bottom = std::max(bottom, y);
  }
  [[nodiscard]] bool overlaps(const box_t &other) const noexcept
  {
    return left < other.right && other.left < right && top < other.bottom && other.top < bottom;
  }
};

struct walk_t
{
  const view_t &view;
  int depth;
  box_t seen; // what the view shows, as a box of the world
  std::vector<placed_tile_t> out;

  void visit(tile_id_t id, int wrap)
  {
    // Two rectangles, one turned against the other, are apart exactly when they are apart along a
    // side of either: so compare their boxes in the world and again in pixels.
    const double size = std::exp2(-id.z);
    const double left = id.x * size + wrap;
    const double top = id.y * size;
    if (!seen.overlaps({left, top, left + size, top + size}))
      return;
    box_t pixels;
    for (int i = 0; i < 4; ++i)
    {
      const auto corner = view.to_pixel({left + (i & 1) * size, top + (i >> 1) * size});
      pixels.add(corner.x, corner.y);
    }
    if (!pixels.overlaps({0, 0, double(view.size.width), double(view.size.height)}))
      return;
    if (id.z == depth)
    {
      out.push_back({id, wrap});
      return;
    }
    for (int i = 0; i < 4; ++i)
      visit(id.child(i), wrap);
  }
};
} // namespace

std::vector<placed_tile_t> cover(const view_t &view, int zoom_most)
{
  if (view.size.width <= 0 || view.size.height <= 0)
    return {};
  walk_t walk{.view = view, .depth = std::clamp(int(std::floor(view.zoom)), 0, zoom_most), .seen = {}, .out = {}};
  for (int i = 0; i < 4; ++i)
  {
    const auto corner = view.to_world({double((i & 1) * view.size.width), double((i >> 1) * view.size.height)});
    walk.seen.add(corner.x, corner.y);
  }
  for (int wrap = int(std::floor(walk.seen.left)); wrap <= int(std::floor(walk.seen.right)); ++wrap)
    walk.visit({}, wrap);
  const double size = std::exp2(-walk.depth);
  std::ranges::stable_sort(walk.out, {},
                           [&](const placed_tile_t &tile)
                           {
                             const double dx = (tile.id.x + 0.5) * size + tile.wrap - view.center.x;
                             const double dy = (tile.id.y + 0.5) * size - view.center.y;
                             return dx * dx + dy * dy;
                           });
  return std::move(walk.out);
}
} // namespace tessera
