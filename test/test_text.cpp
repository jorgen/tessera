#include <doctest/doctest.h>

#include "distance_field.h"

using namespace tessera;

TEST_CASE("text: a distance field says how far the outline is, and on which side")
{
  // A square of 20 pixels with a hole of 10, whose corners are at whole pixels: 26.6, y up.
  const auto at = [](int x, int y) { return FT_Vector{x * 64, y * 64}; };
  FT_Vector points[] = {at(0, 0), at(0, 20), at(20, 20), at(20, 0), at(5, 5), at(15, 5), at(15, 15), at(5, 15)};
  unsigned char tags[] = {1, 1, 1, 1, 1, 1, 1, 1};
  unsigned short ends[] = {3, 7};
  FT_Outline outline{};
  outline.n_contours = 2;
  outline.n_points = 8;
  outline.points = points;
  outline.tags = tags;
  outline.contours = ends;
  const auto field = distance_field(outline, 8);
  CHECK(field.left == -8);
  CHECK(field.top == -28);
  REQUIRE(field.width == 36);
  REQUIRE(field.height == 36);
  const auto texel = [&](int x, int y) { return int(field.texels[std::size_t(y * field.width + x)]); };
  // A texel's middle is half a pixel from its side, and 16 is a pixel.
  CHECK(texel(8, 18) == 128 + 8);
  CHECK(texel(7, 18) == 128 - 8);
  CHECK(texel(10, 18) == 128 + 16 * 2 + 8);
  CHECK(texel(13, 18) == 128 - 8);
  CHECK(texel(18, 18) == 128 - 16 * 4 - 8);
  CHECK(texel(0, 18) == 128 - 16 * 7 - 8);
  CHECK(texel(0, 0) == 0);

  CHECK(distance_field(FT_Outline{}, 8).texels.empty());
}
