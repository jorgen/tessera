#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

// What the map needs of a GPU, and nothing of any one graphics API.
//
// The split is dewfall's: the map never draws, it says what there is to draw. It makes buffers and
// textures through device_t and hands it a list of draws; a draw names a kind (fill, line or glyph),
// where its data is and the few numbers its shader wants. A backend owns everything else: its
// shaders, its pipelines, its memory, and when something destroyed is really let go. So a new
// backend is one implementation of device_t, and three shaders.
//
// A map with heights is drawn in two steps: flat, into targets of its own, and then as a scene, whose
// ground is a mesh with those pictures on it. scene_draw_t is one part of a scene.
//
// A device_t is used from one thread. Everything drawn is in pixels of the target, y down.
namespace tessera::gpu
{
struct extent_t
{
  int width = 0;
  int height = 0;
  friend bool operator==(const extent_t &, const extent_t &) = default;
};

struct region_t
{
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

// Handles. Zero is none; one that was destroyed is never given out again.
struct buffer_t
{
  std::uint32_t id = 0;
  explicit operator bool() const noexcept
  {
    return id != 0;
  }
  friend bool operator==(const buffer_t &, const buffer_t &) = default;
};

struct texture_t
{
  std::uint32_t id = 0;
  explicit operator bool() const noexcept
  {
    return id != 0;
  }
};

struct target_t
{
  std::uint32_t id = 0;
  explicit operator bool() const noexcept
  {
    return id != 0;
  }
};

enum class buffer_kind_t : std::uint8_t
{
  vertex,
  index, // std::uint32_t
};

// ---- what is in a vertex buffer, by draw_type_t.

// fill: a corner of a triangle, in the draw's own units.
struct fill_vertex_t
{
  std::int16_t x = 0;
  std::int16_t y = 0;
};
static_assert(sizeof(fill_vertex_t) == 4);

// line: one segment, drawn as an instance with round ends, so that segments that share a point join
// without anything having been computed for the joint. `along` is how far down the line it starts,
// for dashes.
struct line_segment_t
{
  std::int16_t x0 = 0;
  std::int16_t y0 = 0;
  std::int16_t x1 = 0;
  std::int16_t y1 = 0;
  float along = 0;
};
static_assert(sizeof(line_segment_t) == 12);

// glyph: one quad, drawn as an instance from a distance field in an r8 texture, 0.5 at the outline
// and more inside. The box is in the glyph's own pixels from its pen; `axis` is where one of those
// goes in the target, so it turns and scales it.
struct glyph_t
{
  float pen[2] = {};
  float axis[2] = {1, 0};
  float box[4] = {};                   // left, top, width, height
  std::uint16_t texels[4] = {};        // left, top, width, height
  std::array<std::uint8_t, 4> color{}; // sRGB, straight alpha
  float grow = 0;                      // pixels of the target the outline is moved out by: a halo
};
static_assert(sizeof(glyph_t) == 48);

// ---- draws.

enum class draw_type_t : std::uint8_t
{
  fill,
  line,
  glyph,
};

// What a draw's shader reads beside its vertices. A backend passes it on as it is, so the layout is
// the shader's.
struct constants_t
{
  // The draw's units to pixels of the target: a 2x2 matrix by columns, then where 0, 0 goes. Glyphs
  // are in pixels already and use neither.
  float matrix[4] = {1, 0, 0, 1};
  float offset[2] = {};
  // Filled in by the backend.
  float target[2] = {};
  // Nothing is drawn outside this, in the draw's units: left, top, right, bottom.
  float clip[4] = {-1e9f, -1e9f, 1e9f, 1e9f};
  float color[4] = {}; // sRGB, straight alpha
  // line: its width in pixels, and its dashes and the gaps between them, 0 for none.
  float width = 1;
  float dash = 0;
  float gap = 0;
  // glyph: how far from the outline the texture reaches, in texels.
  float spread = 0;
  // line: how many pixels its edges fade over beyond the one that smooths them. 0 is a sharp line.
  float soft = 0;
  // line: 0 has round ends. 1 rounds only the outside of a bend, so that where a line ends its edge
  // does not go across the one it meets. 2 is that, and only the side to the right of the way the
  // segment goes (y is down): the inside of a polygon's outline. It is then no wider on that side
  // than the segment's `along` modulo 512, and its start and its end are only rounded if 512 and 1024
  // were added to that.
  float form = 0;
  // glyph: the size of its texture.
  float atlas[2] = {1, 1};
};
static_assert(sizeof(constants_t) == 96);

struct draw_t
{
  draw_type_t type = draw_type_t::fill;
  buffer_t vertices;
  buffer_t indices; // fill only
  // Indices for a fill; segments or glyphs for the others.
  std::uint32_t first = 0;
  std::uint32_t count = 0;
  texture_t texture; // glyph only
  constants_t constants;
};

// ---- a scene: what has a height, and hides what is behind it.

// A corner of a triangle of the ground or of something that stands on it, or one point of a cloud.
// x to the east and y to the south in the draw's own units, z up in metres.
struct solid_vertex_t
{
  std::int16_t x = 0;
  std::int16_t y = 0;
  float z = 0;
  // ground and solid: which way the surface faces, by the same axes, with 128 for 0 and 255 for
  // 1, and how bright it is, 255 for as bright as the light makes it. point: its colour, sRGB.
  std::array<std::uint8_t, 4> look{};
};
static_assert(sizeof(solid_vertex_t) == 12);

enum class scene_type_t : std::uint8_t
{
  ground, // indexed triangles that show `picture`
  solid,  // indexed triangles of one colour
  point,  // squares that face the camera, an instance each
};

// The size of constants_t, and the same block in the shader.
struct scene_constants_t
{
  // The draw's units and metres to clip space, by columns: x to the right and y down from -1 to 1, z
  // from 0 to 1, and w how far away it is, where 1 is as far as the middle of the picture. A backend
  // passes it on as it is; the shader turns y and z to what its API has.
  float clip[16] = {};
  // ground: a 2x2 matrix by columns and an offset, from the draw's units to where in the picture, 0 to
  //         1; how far away the picture ends, 0 for never, over the last part of which it is seen
  //         through; and how much of the light there is, 0 to 1.
  // solid:  its colour, sRGB, straight alpha.
  // point:  the target's size in pixels; how large a point is where it is as far as the middle, and
  //         how small it gets, both in pixels; and a colour that each point's own is multiplied by.
  float own[8] = {};
};
static_assert(sizeof(scene_constants_t) == sizeof(constants_t));

struct scene_draw_t
{
  scene_type_t type = scene_type_t::ground;
  buffer_t vertices;
  buffer_t indices; // not for points
  std::uint32_t first = 0;
  std::uint32_t count = 0;
  target_t picture; // ground only: another target, that was drawn into before
  scene_constants_t constants;
};

struct stats_t
{
  std::uint64_t buffer_bytes = 0; // in buffers that are alive
  std::uint32_t buffers = 0;
  std::uint32_t memory_blocks = 0; // allocations made from the driver
};

template <typename T>
using result_t = std::expected<T, std::string>;

// The backends. Each has a header of its own here, for a program that shares a device with something
// else; api.h makes one from its name.
enum class api_t : std::uint8_t
{
  automatic,
  vulkan,
  gl,
  d3d11,
  d3d12,
  metal,
  webgpu,
};

class device_t
{
public:
  virtual ~device_t() = default;

  [[nodiscard]] virtual std::string name() const = 0;

  // A buffer that does not change, with what is in it. The bytes are copied before this returns.
  [[nodiscard]] virtual result_t<buffer_t> create_buffer(buffer_kind_t kind, std::span<const std::byte> data) = 0;
  // A buffer for the next render() only: what is made afresh every frame. It is not destroyed.
  [[nodiscard]] virtual result_t<buffer_t> create_transient(buffer_kind_t kind, std::span<const std::byte> data) = 0;
  // Anything may be destroyed at once after a render() that used it.
  virtual void destroy(buffer_t buffer) = 0;

  // One byte a texel, all zero.
  [[nodiscard]] virtual result_t<texture_t> create_texture(extent_t extent) = 0;
  // `data` is region.width * region.height bytes. Seen by the next render() and after.
  [[nodiscard]] virtual result_t<void> update(texture_t texture, region_t region, std::span<const std::uint8_t> data) = 0;
  virtual void destroy(texture_t texture) = 0;

  // A picture to draw into, multisampled inside and resolved to sRGB RGBA.
  [[nodiscard]] virtual result_t<target_t> create_target(extent_t extent) = 0;
  virtual void destroy(target_t target) = 0;

  // Clear `target` to `background` and draw, in order: `scene` first, each part of it hidden by what
  // is nearer, and `draws` over all of that. What was drawn before is replaced. Of parts equally far
  // away the later one is seen, so that a surface may be drawn again over itself.
  [[nodiscard]] virtual result_t<void> render(target_t target, const std::array<float, 4> &background, std::span<const scene_draw_t> scene, std::span<const draw_t> draws) = 0;
  [[nodiscard]] result_t<void> render(target_t target, const std::array<float, 4> &background, std::span<const draw_t> draws)
  {
    return render(target, background, {}, draws);
  }
  // The picture as sRGB RGBA, rows from the top. Waits for the GPU.
  [[nodiscard]] virtual result_t<std::vector<std::uint8_t>> read(target_t target) = 0;

  [[nodiscard]] virtual stats_t stats() const = 0;
};

template <typename T>
std::span<const std::byte> bytes_of(const std::vector<T> &values)
{
  return std::as_bytes(std::span<const T>(values));
}
} // namespace tessera::gpu
