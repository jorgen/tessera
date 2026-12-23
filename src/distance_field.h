#pragma once

#include <cstdint>
#include <vector>

#include <ft2build.h>
#include FT_OUTLINE_H

namespace tessera
{
// A glyph as distances to its outline: 128 on it, 127 more `spread` pixels inside, none that far
// outside. `left` and `top` are from the pen, y down.
struct distance_field_t
{
  int left = 0;
  int top = 0;
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> texels;
};

// The same as FreeType's own renderer for it (FT_RENDER_MODE_SDF), which takes some 4 ms for a
// glyph: it solves for the nearest point of each curve at each pixel. Here curves are lines first,
// and a line only looks at the pixels it is near.
[[nodiscard]] distance_field_t distance_field(const FT_Outline &outline, int spread);
} // namespace tessera
