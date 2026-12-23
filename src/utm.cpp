#include "tessera/utm.h"

#include <cmath>
#include <numbers>

namespace tessera
{
namespace
{
constexpr double pi = std::numbers::pi;

// Krüger's series for the transverse Mercator projection, on the GRS80 ellipsoid: to a millimetre
// inside a zone.
struct series_t
{
  static constexpr double n = 1 / (2 * 298.257222101 - 1);
  static constexpr double radius = 6378137.0 / (1 + n) * (1 + n * n / 4 + n * n * n * n / 64) * 0.9996;
  static constexpr double forth[] = {n / 2 - 2 * n * n / 3 + 5 * n * n * n / 16, 13 * n *n / 48 - 3 * n * n * n / 5, 61 * n * n * n / 240};
  static constexpr double back[] = {n / 2 - 2 * n * n / 3 + 37 * n * n * n / 96, n *n / 48 + n * n * n / 15, 17 * n * n * n / 480};
  static constexpr double latitude[] = {2 * n - 2 * n * n / 3 - 2 * n * n * n, 7 * n *n / 3 - 8 * n * n * n / 5, 56 * n * n * n / 15};
};

double middle_of(int zone)
{
  return (zone * 6 - 183) * pi / 180;
}
} // namespace

utm_t to_utm(lat_lon_t place, int zone) noexcept
{
  const double lat = place.lat * pi / 180;
  const double lon = place.lon * pi / 180 - middle_of(zone);
  const double c = 2 * std::sqrt(series_t::n) / (1 + series_t::n);
  const double t = std::sinh(std::atanh(std::sin(lat)) - c * std::atanh(c * std::sin(lat)));
  const double x = std::atan2(t, std::cos(lon));
  const double y = std::asinh(std::sin(lon) / std::sqrt(t * t + std::cos(lon) * std::cos(lon)));
  double east = y;
  double north = x;
  for (int i = 0; i < 3; ++i)
  {
    const double times = 2 * (i + 1);
    east += series_t::forth[i] * std::cos(times * x) * std::sinh(times * y);
    north += series_t::forth[i] * std::sin(times * x) * std::cosh(times * y);
  }
  return {500000 + series_t::radius * east, series_t::radius * north};
}

lat_lon_t from_utm(utm_t place, int zone) noexcept
{
  const double x = place.north / series_t::radius;
  const double y = (place.east - 500000) / series_t::radius;
  double turned = x;
  double across = y;
  for (int i = 0; i < 3; ++i)
  {
    const double times = 2 * (i + 1);
    turned -= series_t::back[i] * std::sin(times * x) * std::cosh(times * y);
    across -= series_t::back[i] * std::cos(times * x) * std::sinh(times * y);
  }
  const double c = std::asin(std::sin(turned) / std::cosh(across));
  double lat = c;
  for (int i = 0; i < 3; ++i)
    lat += series_t::latitude[i] * std::sin(2 * (i + 1) * c);
  return {lat * 180 / pi, (middle_of(zone) + std::atan2(std::sinh(across), std::cos(turned))) * 180 / pi};
}
} // namespace tessera
