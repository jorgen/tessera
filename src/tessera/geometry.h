#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "tessera/gpu/gpu.h"
#include "tessera/style.h"
#include "tessera/view.h"

// A tile's bytes made into what a GPU is given. It touches nothing shared, so it runs on a worker.
namespace tessera
{
// Where a shape is: indices of a fill, segments of a line.
struct range_t
{
  std::uint32_t first = 0;
  std::uint32_t count = 0;
};

struct tile_label_t
{
  std::uint16_t style = 0; // in style_t::labels
  std::string text;
  // One point, or the line to write along. In tile_units.
  std::vector<gpu::fill_vertex_t> points;
  double population = 0;
  double area = 0; // of what it names, square metres as the projection has them; 0 if not known
};

// The outlines of a tile's buildings, for raising them: as the tile has them, so they may reach a
// little outside it.
struct outlines_t
{
  std::vector<gpu::fill_vertex_t> corners;
  std::vector<std::uint32_t> rings;     // where each ends in `corners`
  std::vector<std::uint32_t> buildings; // where each ends in `rings`: its outside, and then its yards
};

struct tile_mesh_t
{
  std::vector<gpu::fill_vertex_t> vertices;
  std::vector<std::uint32_t> indices;
  std::vector<gpu::line_segment_t> segments;
  std::vector<range_t> shapes; // by style_t::shapes
  std::vector<tile_label_t> labels;
  outlines_t outlines; // of style_t::buildings

  [[nodiscard]] std::size_t gpu_bytes() const noexcept
  {
    return vertices.size() * sizeof(gpu::fill_vertex_t) + indices.size() * sizeof(std::uint32_t) + segments.size() * sizeof(gpu::line_segment_t);
  }
};

// Where the time went, in seconds.
struct build_times_t
{
  double read = 0;        // the tile and its features' geometry
  double cut = 0;         // polygons, at the tile's sides and in halves
  double triangulate = 0; // and checking that it covered them
  double lines = 0;
  double labels = 0;
};

// Everything is cut at the tile's sides: tiles carry a little of their neighbours, which would be
// drawn twice.
[[nodiscard]] std::expected<tile_mesh_t, std::string> build_tile(std::span<const std::byte> bytes, const style_t &style, build_times_t *times = nullptr);
} // namespace tessera
