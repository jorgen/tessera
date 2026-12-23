#pragma once

#include <span>

#include "tessera/gpu/gpu.h"

namespace tessera
{
// For each segment of polygons' outlines, in the order of their rings, how far into the polygon a
// line along it may reach before it comes near the other side: put in `along`, which an outline has
// no other use for. No more than shore_most, in units of a tile. Twice shore_most is added to it if
// the segment's start is to be round, and four times if its end is; the line shader takes the
// three apart.
inline constexpr float shore_most = 256;
inline constexpr unsigned shore_round_start = 1;
inline constexpr unsigned shore_round_end = 2;
void measure_shores(std::span<gpu::line_segment_t> segments);
} // namespace tessera
