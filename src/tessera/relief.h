#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "tessera/geometry.h"
#include "tessera/gpu/gpu.h"
#include "tessera/survey.h"
#include "tessera/view.h"

// A survey's points made into what a GPU is given. It touches nothing shared, so it runs on a worker.
namespace tessera
{
// The ground of one tile, and what stands on it as points.
struct relief_t
{
  // Of a tile's side: the ground is a grid of so many squares.
  static constexpr int cells = 64;
  static constexpr int side = cells + 1;
  // A skirt hangs from each side, so that there is no gap to a neighbour of another size.
  static constexpr int vertex_count = side * side + 4 * side;

  std::vector<float> heights; // side * side of them, by rows from the north
  float low = 0;
  float high = 0;
  std::vector<gpu::solid_vertex_t> vertices;
  // By kind: plants, then the rest, then buildings. Their colour is how bright they are.
  std::vector<gpu::solid_vertex_t> points;
  std::uint32_t plants = 0;
  std::uint32_t others = 0;
  // About how far a point is from the next, metres.
  float spacing = 1;

  // In the tile's units; outside it, as at its side.
  [[nodiscard]] float at(double x, double y) const noexcept;
};

// The ground of a tile as it is known without a survey: at the corners of its relief_t's cells, and of one
// more to every side.
struct land_t
{
  static constexpr int wide = relief_t::side + 2;
  std::vector<float> heights; // wide * wide of them
  // In the tile's units.
  [[nodiscard]] float at(double x, double y) const noexcept;
};

// The triangles of every relief_t: `vertices` always has the same shape.
[[nodiscard]] std::vector<std::uint32_t> relief_indices();

// Where a tile's buildings are, for telling what is of a house from what is of a tree: few scans say.
// A place is a building's up to so much outside its outline, as roofs reach over their walls.
class footprints_t
{
public:
  static constexpr int across = 2048;
  footprints_t(tile_id_t tile, const outlines_t &outlines);
  // Of a place in `tile`'s units, where that is the tile this is of or one inside it.
  [[nodiscard]] bool built(tile_id_t tile, float x, float y) const noexcept;

private:
  tile_id_t _tile;
  std::vector<bool> _built;
};

// Those of a tile whose ground is as high as `height` says, which is asked a little outside too.
[[nodiscard]] std::vector<gpu::solid_vertex_t> relief_vertices(tile_id_t tile, const std::function<float(double, double)> &height);

// How many units outside its tile the ground's points are wanted from.
constexpr double relief_margin = 2.0 * tile_units / relief_t::cells;

// `parent` is the tile one zoom further out, null for the first: where a tile has no points of the
// ground, under a building or on water, it goes on as the parent does, so that neighbours agree.
// Towards the end of `bounds` the ground goes over into `land`, or without that down to 0. With `footprints`, what stands in one is a
// building's; and where the samples tell no kinds apart, what stands outside is a plant.
[[nodiscard]] relief_t build_relief(tile_id_t tile, std::span<const sample_t> samples, const relief_t *parent, const bounds_t &bounds, const footprints_t *footprints = nullptr, const land_t *land = nullptr);

// Whether a tile and what is just round it are so far inside that land_t does not show in it.
[[nodiscard]] bool all_inside(tile_id_t tile, const bounds_t &bounds) noexcept;

// Buildings with their walls: each outline raised to the points in it, with the planes of its roof where
// there are enough to tell (src/roof.h), and level where not. A building with no points is left out.
struct solids_t
{
  std::vector<gpu::solid_vertex_t> vertices;
  std::vector<std::uint32_t> indices;
  std::uint32_t buildings = 0;
  float low = 0;
  float high = 0;
};
[[nodiscard]] solids_t build_solids(tile_id_t tile, const outlines_t &outlines, std::span<const sample_t> samples, const bounds_t &bounds, const land_t *land = nullptr);
} // namespace tessera
