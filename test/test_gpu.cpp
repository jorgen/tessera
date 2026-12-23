#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <vector>

#include "device.h"
#if !defined(__EMSCRIPTEN__)
#include "tessera/gpu/vulkan.h"
#endif

using namespace tessera::gpu;

namespace
{
using pixel_t = std::array<int, 3>;

struct picture_t
{
  std::vector<std::uint8_t> bytes;
  int width;
  [[nodiscard]] pixel_t at(int x, int y) const
  {
    const auto *p = bytes.data() + (std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4;
    return {p[0], p[1], p[2]};
  }
};

constexpr std::array<float, 4> white{1, 1, 1, 1};
constexpr pixel_t paper{255, 255, 255};
constexpr pixel_t red{255, 0, 0};

struct fixture_t
{
  device_t &device;
  target_t target;

  explicit fixture_t(device_t &d)
    : device(d)
  {
    auto made = device.create_target({64, 64});
    REQUIRE(made);
    target = *made;
  }

  picture_t draw(const std::vector<draw_t> &draws)
  {
    const auto done = device.render(target, white, draws);
    REQUIRE_MESSAGE(done, (done ? "" : done.error()));
    auto read = device.read(target);
    REQUIRE(read);
    return {std::move(*read), 64};
  }

  template <typename T>
  buffer_t buffer(buffer_kind_t kind, const std::vector<T> &data)
  {
    auto made = device.create_buffer(kind, bytes_of(data));
    REQUIRE(made);
    return *made;
  }
};

draw_t red_draw(draw_type_t type, buffer_t vertices, std::uint32_t count)
{
  draw_t draw{.type = type, .vertices = vertices, .count = count};
  draw.constants.color[0] = 1;
  draw.constants.color[3] = 1;
  return draw;
}
} // namespace

TEST_CASE("gpu: a fill, moved, scaled and clipped")
{
  on_each_device(
    [](device_t &device)
    {
      fixture_t on(device);
      const auto vertices = on.buffer<fill_vertex_t>(buffer_kind_t::vertex, {{0, 0}, {10, 0}, {10, 10}, {0, 10}});
      auto draw = red_draw(draw_type_t::fill, vertices, 6);
      draw.indices = on.buffer<std::uint32_t>(buffer_kind_t::index, {0, 1, 2, 0, 2, 3});
      draw.constants.matrix[0] = draw.constants.matrix[3] = 2;
      draw.constants.offset[0] = 20;
      draw.constants.offset[1] = 30;
      auto picture = on.draw({draw});
      CHECK(picture.at(20, 30) == red);
      CHECK(picture.at(39, 49) == red);
      CHECK(picture.at(19, 30) == paper);
      CHECK(picture.at(40, 49) == paper);
      CHECK(picture.at(39, 50) == paper);

      // The clip is in the draw's units: the right half.
      draw.constants.clip[0] = 5;
      picture = on.draw({draw});
      CHECK(picture.at(29, 40) == paper);
      CHECK(picture.at(30, 40) == red);

      // And turned a quarter with it: right is now down.
      draw.constants.matrix[0] = draw.constants.matrix[3] = 0;
      draw.constants.matrix[1] = 2;
      draw.constants.matrix[2] = -2;
      draw.constants.offset[0] = 40;
      picture = on.draw({draw});
      CHECK(picture.at(30, 39) == paper);
      CHECK(picture.at(30, 40) == red);
    });
}

TEST_CASE("gpu: two parts of a clipped fill meet with no gap and no overlap")
{
  on_each_device(
    [](device_t &device)
    {
      fixture_t on(device);
      const auto vertices = on.buffer<fill_vertex_t>(buffer_kind_t::vertex, {{0, 0}, {8192, 0}, {8192, 8192}, {0, 8192}});
      auto left = red_draw(draw_type_t::fill, vertices, 6);
      left.indices = on.buffer<std::uint32_t>(buffer_kind_t::index, {0, 1, 2, 0, 2, 3});
      // Half see-through, so that a pixel drawn twice shows, turned, and off the pixels.
      left.constants.color[3] = 0.5f;
      const float unit = 100.0f / 8192;
      left.constants.matrix[0] = left.constants.matrix[3] = unit * 0.8f;
      left.constants.matrix[1] = unit * 0.6f;
      left.constants.matrix[2] = -unit * 0.6f;
      left.constants.offset[0] = 22.37f;
      left.constants.offset[1] = -38.21f;
      auto right = left;
      left.constants.clip[2] = 4096;
      right.constants.clip[0] = 4096;
      const auto picture = on.draw({left, right});
      const auto middle = picture.at(32, 32);
      CHECK(middle != paper);
      int odd = 0;
      for (int y = 16; y < 48; ++y)
      {
        for (int x = 16; x < 48; ++x)
          odd += picture.at(x, y) == middle ? 0 : 1;
      }
      CHECK(odd == 0);
    });
}

TEST_CASE("gpu: a line has its width, round ends and dashes")
{
  on_each_device(
    [](device_t &device)
    {
      fixture_t on(device);
      const auto segments = on.buffer<line_segment_t>(buffer_kind_t::vertex, {{10, 32, 30, 32, 0}, {30, 32, 54, 32, 20}});
      auto draw = red_draw(draw_type_t::line, segments, 2);
      draw.constants.width = 8;
      auto picture = on.draw({draw});
      CHECK(picture.at(20, 28) == red);
      CHECK(picture.at(20, 35) == red);
      CHECK(picture.at(20, 27) == paper);
      CHECK(picture.at(20, 36) == paper);
      CHECK(picture.at(30, 32) == red);
      CHECK(picture.at(7, 32) == red);   // the round end
      CHECK(picture.at(6, 28) == paper); // and its corner

      draw.constants.dash = 6;
      draw.constants.gap = 6;
      picture = on.draw({draw});
      CHECK(picture.at(13, 32) == red);
      CHECK(picture.at(19, 32) == paper);
      CHECK(picture.at(37, 32) == red); // 27 along, over the joint
      CHECK(picture.at(43, 32) == paper);

      // Only the second segment.
      draw.constants.dash = 0;
      draw.first = 1;
      draw.count = 1;
      picture = on.draw({draw});
      CHECK(picture.at(15, 32) == paper);
      CHECK(picture.at(40, 32) == red);
    });
}

TEST_CASE("gpu: a line that is round only at bends, and one inside an outline")
{
  on_each_device(
    [](device_t &device)
    {
      fixture_t on(device);
      const auto line = [&](std::vector<line_segment_t> segments, float width, float form)
      {
        const auto count = std::uint32_t(segments.size());
        auto draw = red_draw(draw_type_t::line, on.buffer<line_segment_t>(buffer_kind_t::vertex, segments), count);
        draw.constants.width = width;
        draw.constants.form = form;
        return on.draw({draw});
      };
      auto picture = line({{10, 32, 40, 32, 0}, {40, 32, 40, 60, 0}}, 16, 1);
      CHECK(picture.at(20, 25) == red);
      CHECK(picture.at(5, 32) == paper);  // no round end
      CHECK(picture.at(44, 28) != paper); // the outside of the bend

      // To the right of the way it goes, no further than it says, and round where that was asked for.
      picture = line({{10, 20, 40, 20, 512 * 2 + 100}}, 24, 2);
      CHECK(picture.at(20, 22) == red);
      CHECK(picture.at(20, 30) == red);
      CHECK(picture.at(20, 34) == paper);
      CHECK(picture.at(20, 17) == paper);
      CHECK(picture.at(6, 24) == paper);
      CHECK(picture.at(45, 24) == red);
      picture = line({{10, 20, 40, 20, 6}}, 24, 2);
      CHECK(picture.at(20, 24) == red);
      CHECK(picture.at(20, 28) == paper);
      CHECK(picture.at(45, 24) == paper);
    });
}

TEST_CASE("gpu: a glyph from a distance field, and what is destroyed while it is used")
{
  on_each_device(
    [](device_t &device)
    {
      fixture_t on(device);
      auto texture = device.create_texture({32, 32});
      REQUIRE(texture);
      // A field that is inside in its left half: 0.5 at column 8, a texel a step.
      std::vector<std::uint8_t> field(16 * 16);
      for (int i = 0; i < 256; ++i)
        field[std::size_t(i)] = std::uint8_t(std::clamp(128 + int((8 - (i % 16 + 0.5)) * 127 / 8), 0, 255));
      REQUIRE(device.update(*texture, {4, 4, 16, 16}, field));
      CHECK_FALSE(device.update(*texture, {20, 4, 16, 16}, field));
      const std::vector<glyph_t> glyphs = {{.pen = {10, 10}, .axis = {2, 0}, .box = {0, 0, 16, 16}, .texels = {4, 4, 16, 16}, .color = {255, 0, 0, 255}}};
      auto transient = device.create_transient(buffer_kind_t::vertex, bytes_of(glyphs));
      REQUIRE(transient);
      draw_t draw{.type = draw_type_t::glyph, .vertices = *transient, .count = 1, .texture = *texture};
      draw.constants.spread = 8;
      draw.constants.atlas[0] = draw.constants.atlas[1] = 32;
      const auto picture = on.draw({draw});
      CHECK(picture.at(20, 20) == red);
      CHECK(picture.at(24, 20) == red);
      CHECK(picture.at(28, 20) == paper);
      // A transient is for one frame.
      CHECK_FALSE(device.render(on.target, white, std::vector{draw}));

      // Many frames that each destroy what they drew.
      for (int i = 0; i < 20; ++i)
      {
        auto fill = red_draw(draw_type_t::fill, on.buffer<fill_vertex_t>(buffer_kind_t::vertex, std::vector<fill_vertex_t>(3000)), 3);
        fill.indices = on.buffer<std::uint32_t>(buffer_kind_t::index, {0, 1, 2});
        REQUIRE(device.render(on.target, white, std::vector{fill}));
        device.destroy(fill.vertices);
        device.destroy(fill.indices);
      }
      CHECK(device.stats().buffer_bytes == 0);
      CHECK(device.stats().memory_blocks <= 1);
      device.destroy(on.target);
      CHECK_FALSE(device.read(on.target));
    });
}

namespace
{
// x and y are pixels of a 64 by 64 target where w is 1, and z is how near, 0 to 1.
scene_draw_t flat_part(scene_type_t type, buffer_t vertices, buffer_t indices, std::uint32_t count)
{
  scene_draw_t part{.type = type, .vertices = vertices, .indices = indices, .count = count};
  auto &clip = part.constants.clip;
  clip[0] = clip[5] = 1.0f / 32;
  clip[10] = -1;
  clip[12] = clip[13] = -1;
  clip[14] = clip[15] = 1;
  return part;
}
} // namespace

TEST_CASE("gpu: a scene hides what is behind, shows pictures on its ground, and goes under the draws")
{
  on_each_device(
    [](device_t &device)
    {
      fixture_t on(device);
      const auto quad = [&](int left, int top, int right, int bottom, float z, std::array<std::uint8_t, 4> look = {128, 128, 255, 255})
      {
        const auto at = [&](int x, int y) { return solid_vertex_t{std::int16_t(x), std::int16_t(y), z, look}; };
        return on.buffer<solid_vertex_t>(buffer_kind_t::vertex, {at(left, top), at(right, top), at(right, bottom), at(left, bottom)});
      };
      const auto corners = on.buffer<std::uint32_t>(buffer_kind_t::index, {0, 1, 2, 0, 2, 3});

      // A picture that is red above and as it was below.
      auto picture = device.create_target({32, 32});
      REQUIRE(picture);
      auto half = red_draw(draw_type_t::fill, on.buffer<fill_vertex_t>(buffer_kind_t::vertex, {{0, 0}, {32, 0}, {32, 16}, {0, 16}}), 6);
      half.indices = corners;
      REQUIRE(device.render(*picture, white, std::vector{half}));

      auto ground = flat_part(scene_type_t::ground, quad(0, 0, 64, 64, 0.2f), corners, 6);
      ground.picture = *picture;
      ground.constants.own[0] = ground.constants.own[3] = 1.0f / 64;
      ground.constants.own[7] = 1;
      auto near = flat_part(scene_type_t::solid, quad(8, 8, 24, 56, 0.8f), corners, 6);
      near.constants.own[2] = near.constants.own[3] = 1; // blue
      auto far = flat_part(scene_type_t::solid, quad(16, 8, 40, 56, 0.5f), corners, 6);
      far.constants.own[1] = far.constants.own[3] = 1; // green
      auto points = flat_part(scene_type_t::point, on.buffer<solid_vertex_t>(buffer_kind_t::vertex, {{0, 0, 0.9f}, {50, 32, 0.9f, {0, 0, 255, 255}}, {20, 32, 0.1f, {255, 0, 0, 255}}}), {}, 2);
      points.first = 1;
      points.constants.own[0] = points.constants.own[1] = 64;
      points.constants.own[2] = 4;
      std::fill_n(points.constants.own + 4, 4, 1.0f);
      auto over = red_draw(draw_type_t::fill, on.buffer<fill_vertex_t>(buffer_kind_t::vertex, {{0, 0}, {4, 0}, {4, 64}, {0, 64}}), 6);
      over.indices = corners;

      const std::vector scene{ground, near, far, points};
      const auto done = device.render(on.target, white, scene, std::vector{over});
      if (!done && done.error() == "this backend draws no scenes yet")
        return;
      REQUIRE_MESSAGE(done, (done ? "" : done.error()));
      const picture_t seen{*device.read(on.target), 64};
      using bytes_t = decltype(seen.at(0, 0));
      const bytes_t blue{0, 0, 255};
      const bytes_t green{0, 255, 0};
      CHECK(seen.at(60, 4) == red); // the picture on the ground, its top at the top
      CHECK(seen.at(60, 60) == paper);
      CHECK(seen.at(12, 32) == blue);
      CHECK(seen.at(20, 32) == blue); // before what is behind it, though drawn first; and before the point
      CHECK(seen.at(30, 32) == green);
      CHECK(seen.at(50, 32) == blue); // the point, 4 across
      CHECK(seen.at(48, 30) == blue);
      CHECK(seen.at(47, 32) != blue);
      CHECK(seen.at(52, 32) != blue);
      CHECK(seen.at(2, 60) == red); // over all of it

      // The ground again over itself, where another picture ends: half way between them.
      auto blank = device.create_target({32, 32});
      REQUIRE(blank);
      REQUIRE(device.render(*blank, {0, 0, 1, 1}, std::span<const draw_t>()));
      auto again = ground;
      again.picture = *blank;
      again.constants.own[6] = 1.0f / (1 - 0.065f);
      REQUIRE(device.render(on.target, white, std::vector{ground, again}, {}));
      const picture_t both{*device.read(on.target), 64};
      CHECK(both.at(60, 60)[2] == 255);
      CHECK(std::abs(both.at(60, 60)[0] - 188) <= 2); // half of white's light
      // And flat again into the same target.
      CHECK(on.draw({over}).at(60, 60) == paper);
    });
}

TEST_CASE("gpu: the pictures of a scene are drawn again, made anew, and gone while they are shown")
{
  on_each_device(
    [](device_t &device)
    {
      fixture_t on(device);
      const auto corners = on.buffer<std::uint32_t>(buffer_kind_t::index, {0, 1, 2, 0, 2, 3});
      const std::array<std::uint8_t, 4> up{128, 128, 255, 255};
      auto ground = flat_part(scene_type_t::ground, on.buffer<solid_vertex_t>(buffer_kind_t::vertex, {{0, 0, 0.2f, up}, {64, 0, 0.2f, up}, {64, 64, 0.2f, up}, {0, 64, 0.2f, up}}), corners, 6);
      ground.constants.own[0] = ground.constants.own[3] = 1.0f / 64;
      const auto nothing = std::span<const draw_t>();
      const auto kept = device.create_target({16, 16});
      REQUIRE(kept);
      REQUIRE(device.render(*kept, white, nothing));
      ground.picture = *kept;
      if (const auto done = device.render(on.target, white, std::vector{ground}, {}); !done && done.error() == "this backend draws no scenes yet")
        return;

      // More of them than a device has places for at once.
      for (int i = 0; i < 100; ++i)
      {
        const bool blue = i % 2 == 0;
        const auto passing = device.create_target({16, 16});
        REQUIRE(passing);
        REQUIRE(device.render(*passing, {0, 1, 0, 1}, nothing));
        REQUIRE(device.render(*kept, {blue ? 0.0f : 1.0f, 0, blue ? 1.0f : 0.0f, 1}, nothing));
        auto below = ground;
        below.picture = *passing;
        const auto done = device.render(on.target, white, std::vector{below, ground}, {});
        REQUIRE_MESSAGE(done, (done ? "" : done.error()));
        device.destroy(*passing);
        if (i > 97)
          CHECK((picture_t{*device.read(on.target), 64}.at(32, 32) == pixel_t{blue ? 0 : 255, 0, blue ? 255 : 0}));
      }

      const auto unseen = device.create_target({16, 16});
      REQUIRE(unseen);
      for (const auto wrong : {target_t{}, *unseen, on.target})
      {
        ground.picture = wrong;
        CHECK_FALSE(device.render(on.target, white, std::vector{ground}, {}));
      }
      ground.picture = *kept;
      ground.indices = {};
      CHECK_FALSE(device.render(on.target, white, std::vector{ground}, {}));
    });
}

#if !defined(__EMSCRIPTEN__)
TEST_CASE("gpu: a picture outlives its target for as long as somebody shows it")
{
  const auto device = create_vulkan_device();
  if (!device)
    return;
  fixture_t on(**device);
  const auto view = (*device)->view(on.target);
  (*device)->destroy(on.target);
  CHECK(view.image_view != 0);
  CHECK((*device)->view(on.target).image_view == 0);
}
#endif
