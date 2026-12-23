#pragma once

#include <cstdint>
#include <functional>

#include "tessera/gpu/gpu.h"

namespace tessera
{
// A tile of the web's Mercator square: at zoom z it is cut into 2^z by 2^z, x to the east, y to the
// south.
struct tile_id_t
{
  std::uint8_t z = 0;
  std::uint32_t x = 0;
  std::uint32_t y = 0;
  friend bool operator==(const tile_id_t &, const tile_id_t &) = default;

  // The tile `levels` further out that holds this one.
  [[nodiscard]] tile_id_t ancestor(int levels = 1) const noexcept
  {
    return {std::uint8_t(z - levels), x >> levels, y >> levels};
  }
  // 0 and 1 are the upper two, west first.
  [[nodiscard]] tile_id_t child(int quadrant) const noexcept
  {
    return {std::uint8_t(z + 1), x * 2 + std::uint32_t(quadrant & 1), y * 2 + std::uint32_t(quadrant >> 1)};
  }
  // Which quadrant of the tile at zoom `level` this one is in; level < z.
  [[nodiscard]] int quadrant_at(int level) const noexcept
  {
    const int shift = z - level - 1;
    return int((x >> shift) & 1) | int((y >> shift) & 1) << 1;
  }
  // Itself counts.
  [[nodiscard]] bool contains(const tile_id_t &other) const noexcept
  {
    return other.z >= z && other.ancestor(other.z - z) == *this;
  }
};

// Every tile's own coordinates run from 0 to this, whatever extent its data came with.
constexpr int tile_units = 8192;

// A place in the Mercator square: 0, 0 is its north-west corner and 1, 1 its south-east one.
struct world_t
{
  double x = 0;
  double y = 0;
  friend bool operator==(const world_t &, const world_t &) = default;
};

struct lat_lon_t
{
  double lat = 0;
  double lon = 0;
};

struct pixel_t
{
  double x = 0;
  double y = 0;
};

[[nodiscard]] world_t to_world(lat_lon_t place) noexcept;
[[nodiscard]] lat_lon_t to_lat_lon(world_t world) noexcept;

// What part of the world is shown, and how large. At zoom z the world is 512 * 2^z logical pixels
// across, as in other vector maps, so a tile is shown 512 to 1024 of them wide.
struct view_t
{
  world_t center = {0.5, 0.5};
  double zoom = 0;
  // Radians the map is turned clockwise by.
  double bearing = 0;
  // Radians the camera leans back from looking straight down, up to pitch_most. It goes round the
  // center, which stays in the middle of the picture and as large as the zoom says; what is nearer
  // is larger.
  double pitch = 0;
  // How high the center is, metres: on a hill it is the hill the camera goes round.
  double ground = 0;
  // Of the target, in its own pixels, and how many of those one logical pixel is.
  gpu::extent_t size;
  double scale = 1;

  static constexpr double zoom_most = 20;
  // From here on the horizon would come into the picture before the hills do.
  static constexpr double pitch_most = 1.0471975511965976;
  // How far the camera is from the center, in heights of the picture: it sees 37 degrees of them.
  static constexpr double camera_heights = 1.5;

  [[nodiscard]] double world_pixels() const noexcept;
  // How many pixels a metre is at the center. The projection stretches the world with the latitude,
  // so heights are stretched as much.
  [[nodiscard]] double metre_pixels() const noexcept;

  // A place `altitude` metres up, on the picture. `away` is how far it is from the camera, where the
  // center is 1: things are drawn 1 / away as large. Behind the camera it is not positive, and x and y
  // are nothing then.
  struct seen_t
  {
    double x = 0;
    double y = 0;
    double away = 1;
  };
  [[nodiscard]] seen_t project(world_t world, double altitude) const noexcept;

  // Of what is as high as the center.
  [[nodiscard]] pixel_t to_pixel(world_t world) const noexcept;
  [[nodiscard]] world_t to_world(pixel_t pixel) const noexcept;

  void pan(double dx, double dy) noexcept;
  // Keep what is at `at` there.
  void zoom_about(pixel_t at, double to_zoom) noexcept;
  void turn_about(pixel_t at, double to_bearing) noexcept;

  // Within the world to the north and south and round it to the east and west, and no further out
  // than where the world is as high as the picture.
  void normalize() noexcept;

  friend bool operator==(const view_t &, const view_t &) = default;
};
} // namespace tessera

template <>
struct std::hash<tessera::tile_id_t>
{
  std::size_t operator()(const tessera::tile_id_t &id) const noexcept
  {
    return std::hash<std::uint64_t>()((std::uint64_t(id.z) << 58) ^ (std::uint64_t(id.x) << 29) ^ id.y);
  }
};
