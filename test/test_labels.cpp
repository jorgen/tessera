#include <doctest/doctest.h>

#include "tessera/labels.h"

using namespace tessera;

namespace
{
// Labels on the tile 0/0/0, which fills a picture of 512.
struct scene_t
{
  std::unique_ptr<text_engine_t> text;
  view_t view{.center = {0.5, 0.5}, .zoom = 0, .size = {512, 512}};

  [[nodiscard]] placed_labels_t place(const style_t &style, const std::vector<tile_label_t> &labels) const
  {
    const std::vector<label_tile_t> tiles = {{labels, {}}};
    return place_labels(view, style, tiles, *text);
  }
};

scene_t scene()
{
  auto text = text_engine_t::create();
  REQUIRE_MESSAGE(text, (text ? "" : text.error()));
  return {.text = std::move(*text)};
}

label_style_t look()
{
  return {.filter = {}, .size = {{{0, 16}}}, .color = rgb(0), .halo = {}};
}

float lowest(const placed_labels_t &labels)
{
  float out = 0;
  for (const auto &glyph : labels.glyphs)
    out = std::max(out, glyph.pen[1]);
  return out;
}
} // namespace

TEST_CASE("labels: a long name is broken into lines, and letters are set apart")
{
  const auto on = scene();
  const std::vector<tile_label_t> labels = {{.style = 0, .text = "Bosna i Hercegovina", .points = {{4096, 4096}}}};
  style_t style;
  style.labels = {look()};
  const auto one = on.place(style, labels);
  CHECK(one.labels == 1);
  CHECK(one.glyphs.front().pen[1] == one.glyphs.back().pen[1]);
  style.labels[0].wrap = 6;
  const auto two = on.place(style, labels);
  CHECK(two.labels == 1);
  CHECK(two.glyphs.size() == one.glyphs.size());
  CHECK(two.glyphs.back().pen[1] > two.glyphs.front().pen[1] + 10);
  style.labels[0].wrap = 0;
  style.labels[0].spacing = 0.2f;
  const auto wide = on.place(style, labels);
  CHECK(wide.glyphs.back().pen[0] > one.glyphs.back().pen[0] + 20);
}

TEST_CASE("labels: a name is shown when what it names is large enough, and stands over its dot")
{
  const auto on = scene();
  style_t style;
  style.labels = {look()};
  style.labels[0].least_size = 50;
  // 512 pixels are 40 075 km.
  std::vector<tile_label_t> labels = {{.style = 0, .text = "Mjosa", .points = {{4096, 4096}}, .area = 3e6 * 3e6}};
  CHECK(on.place(style, labels).labels == 0);
  labels[0].area = 5e6 * 5e6;
  CHECK(on.place(style, labels).labels == 1);
  style.labels[0].dot = {{{0, 6}}};
  const auto dotted = on.place(style, labels);
  CHECK(dotted.plates.size() == 2);
  CHECK(lowest(dotted) < 256);
}

TEST_CASE("labels: a shield is upright on its road")
{
  const auto on = scene();
  style_t style;
  style.labels = {look()};
  style.labels[0].along = true;
  style.labels[0].plate = rgb(0xffffff);
  const std::vector<tile_label_t> labels = {{.style = 0, .text = "E6", .points = {{4096, 1000}, {4096, 7000}}}};
  const auto placed = on.place(style, labels);
  CHECK(placed.labels >= 1);
  REQUIRE(placed.plates.size() == placed.labels * 2);
  CHECK(placed.plates.front().line.y0 == placed.plates.front().line.y1);
  for (const auto &glyph : placed.glyphs)
    CHECK(glyph.axis[1] == 0);
}
