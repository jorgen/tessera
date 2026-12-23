#include <doctest/doctest.h>

#include <cmath>

#include "tessera/dew_survey.h"

using namespace tessera;

TEST_CASE("dewfall: UTM and back")
{
  // On the zone's own meridian it is 500 km east, and the equator is 0 north.
  CHECK(to_utm({0, 9}, 32).east == doctest::Approx(500000));
  CHECK(to_utm({0, 9}, 32).north == doctest::Approx(0));
  // The arc from the equator to 60 degrees north is 6654072.8 m on this ellipsoid.
  CHECK(std::abs(to_utm({60, 9}, 32).north - 6654072.8 * 0.9996) < 0.2);
  for (const lat_lon_t place : {lat_lon_t{59.9115, 10.745}, lat_lon_t{45, 6}, lat_lon_t{70, 12}})
  {
    const auto back = from_utm(to_utm(place, 32), 32);
    CHECK(std::abs(back.lat - place.lat) < 1e-8);
    CHECK(std::abs(back.lon - place.lon) < 1e-8);
  }
}
