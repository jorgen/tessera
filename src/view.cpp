#include "tessera/view.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tessera
{
using std::numbers::pi;

world_t to_world(lat_lon_t place) noexcept
{
  // Where the square ends to the north and south.
  const double lat = std::clamp(place.lat, -85.0511287798066, 85.0511287798066) * pi / 180;
  return {place.lon / 360 + 0.5, 0.5 - std::asinh(std::tan(lat)) / (2 * pi)};
}

lat_lon_t to_lat_lon(world_t world) noexcept
{
  return {std::atan(std::sinh((0.5 - world.y) * 2 * pi)) * 180 / pi, (world.x - 0.5) * 360};
}

double view_t::world_pixels() const noexcept
{
  return 512 * scale * std::exp2(zoom);
}

double view_t::metre_pixels() const noexcept
{
  // The cosine of the latitude, from the projection's own y.
  return world_pixels() * std::cosh((0.5 - center.y) * 2 * pi) / 40075016.686;
}

view_t::seen_t view_t::project(world_t world, double altitude) const noexcept
{
  const double pixels = world_pixels();
  const double dx = (world.x - center.x) * pixels;
  const double dy = (world.y - center.y) * pixels;
  const double c = std::cos(bearing);
  const double s = std::sin(bearing);
  const double right = dx * c - dy * s;
  const double down = dx * s + dy * c;
  const double up = (altitude - ground) * metre_pixels();
  const double away = 1 - (down * std::sin(pitch) + up * std::cos(pitch)) / (camera_heights * size.height);
  if (away <= 0)
    return {0, 0, away};
  return {right / away + size.width * 0.5, (down * std::cos(pitch) - up * std::sin(pitch)) / away + size.height * 0.5, away};
}

pixel_t view_t::to_pixel(world_t world) const noexcept
{
  if (pitch != 0)
  {
    const auto seen = project(world, ground);
    return {seen.x, seen.y};
  }
  const double pixels = world_pixels();
  const double dx = (world.x - center.x) * pixels;
  const double dy = (world.y - center.y) * pixels;
  const double c = std::cos(bearing);
  const double s = std::sin(bearing);
  return {dx * c - dy * s + size.width * 0.5, dx * s + dy * c + size.height * 0.5};
}

world_t view_t::to_world(pixel_t pixel) const noexcept
{
  const double pixels = world_pixels();
  double dx = pixel.x - size.width * 0.5;
  double dy = pixel.y - size.height * 0.5;
  if (pitch != 0)
  {
    // Where the line from the camera through the pixel meets the ground. Above the horizon it does
    // not: as far as can be then.
    const double lean = std::sin(pitch) / (camera_heights * size.height);
    dy /= std::max(std::cos(pitch) + dy * lean, 0.02);
    dx *= std::max(1 - dy * lean, 0.02);
  }
  const double c = std::cos(bearing);
  const double s = std::sin(bearing);
  return {center.x + (dx * c + dy * s) / pixels, center.y + (dy * c - dx * s) / pixels};
}

void view_t::pan(double dx, double dy) noexcept
{
  center = to_world({size.width * 0.5 - dx, size.height * 0.5 - dy});
  normalize();
}

void view_t::zoom_about(pixel_t at, double to_zoom) noexcept
{
  const world_t held = to_world(at);
  zoom = to_zoom;
  normalize();
  const world_t now = to_world(at);
  center.x += held.x - now.x;
  center.y += held.y - now.y;
  normalize();
}

void view_t::turn_about(pixel_t at, double to_bearing) noexcept
{
  const world_t held = to_world(at);
  bearing = std::remainder(to_bearing, 2 * pi);
  const world_t now = to_world(at);
  center.x += held.x - now.x;
  center.y += held.y - now.y;
  normalize();
}

void view_t::normalize() noexcept
{
  const double least = size.height > 0 ? std::max(0.0, std::log2(size.height / (512 * scale))) : 0.0;
  zoom = std::clamp(zoom, least, zoom_most);
  pitch = std::clamp(pitch, 0.0, pitch_most);
  center.x -= std::floor(center.x);
  const double half = std::min(0.5, size.height * 0.5 / world_pixels());
  center.y = std::clamp(center.y, half, 1 - half);
}
} // namespace tessera
