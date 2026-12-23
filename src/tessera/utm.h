#pragma once

#include "tessera/view.h"

// The projection that surveys are in: metres in a zone six degrees wide.
namespace tessera
{
struct utm_t
{
  double east = 0;
  double north = 0;
};
// North of the equator. Good to a millimetre inside the zone, and to less than a metre far outside it.
[[nodiscard]] utm_t to_utm(lat_lon_t place, int zone) noexcept;
[[nodiscard]] lat_lon_t from_utm(utm_t place, int zone) noexcept;
} // namespace tessera
