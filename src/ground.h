#pragma once

#include <array>
#include <vector>

#include "tessera/gpu/gpu.h"
#include "tessera/quadtree.h"
#include "tessera/view.h"

// Where things are when the map is not looked at from straight above, or has heights.
//
// The map is drawn flat as ever, into some pictures, and those are laid on the ground. Leant back, the
// near ground is several times as large as the far, and one picture that is sharp in front would be
// mostly wasted behind. So there are a few, each of a strip of the ground and as fine as that needs.
namespace tessera
{
// The heights there are in a view, metres.
struct height_range_t
{
  double low = 0;
  double high = 0;
};

struct ground_picture_t
{
  // Flat, and turned as the view is. Its zoom is the view's, and its scale what makes it as fine as it
  // is: so what is so many pixels wide at a zoom is so at every distance, with no seam.
  view_t view;
  // From how near to how far it is for, as view_t::seen_t::away.
  double from = 0;
  double to = 0;
};

// The nearest first. Each goes on under the last part of the one before it, which is seen through there.
[[nodiscard]] std::vector<ground_picture_t> ground_pictures(const view_t &view, const height_range_t &heights);

// The tiles at `depth` that `view` shows, with whatever is on them between those heights, the nearest
// to the middle first.
[[nodiscard]] std::vector<placed_tile_t> cover_ground(const view_t &view, int depth, const height_range_t &heights);

// A tile's units and metres to clip space, for scene_constants_t::clip.
[[nodiscard]] std::array<float, 16> clip_matrix(const view_t &view, const placed_tile_t &tile);

// Whether any of a tile is in the picture, and how near and far it is.
struct tile_sight_t
{
  bool seen = false;
  double from = 0;
  double to = 0;
};
[[nodiscard]] tile_sight_t sight_of(const view_t &view, const placed_tile_t &tile, const height_range_t &heights);
} // namespace tessera
