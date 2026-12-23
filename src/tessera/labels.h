#pragma once

#include <cstddef>
#include <functional>
#include <span>
#include <vector>

#include "tessera/geometry.h"
#include "tessera/quadtree.h"
#include "tessera/style.h"
#include "tessera/text.h"
#include "tessera/view.h"

namespace tessera
{
// The names of one tile that is drawn.
struct label_tile_t
{
  std::span<const tile_label_t> labels;
  stand_in_t place;
};

// A road's shield or a town's dot, under the names: a line with round ends, in parts of a pixel of
// the picture so that it moves as evenly as the text on it.
struct plate_t
{
  static constexpr float units = 4;
  gpu::line_segment_t line;
  float width = 0; // pixels
  color_t color{};
};

struct placed_labels_t
{
  std::vector<gpu::glyph_t> glyphs;
  std::vector<plate_t> plates; // in the order to draw them, those alike together
  std::size_t labels = 0;
};

// Which names there is room for, and their glyphs. They are placed on the picture rather than in
// the tiles, so they stay upright, keep their size, and one tile's never run into another's.
//
// `height` says how high a place is, metres; without it the ground is level.
[[nodiscard]] placed_labels_t place_labels(const view_t &view, const style_t &style, std::span<const label_tile_t> tiles, text_engine_t &text, const std::function<double(world_t)> &height = nullptr);
} // namespace tessera
