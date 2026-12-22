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

pixel_t view_t::to_pixel(world_t world) const noexcept
{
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
  const double dx = pixel.x - size.width * 0.5;
  const double dy = pixel.y - size.height * 0.5;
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
  center.x -= std::floor(center.x);
  const double half = std::min(0.5, size.height * 0.5 / world_pixels());
  center.y = std::clamp(center.y, half, 1 - half);
}
} // namespace tessera
