#pragma once

#include <expected>
#include <memory>
#include <string>

#include <vio/event_loop.h>
#include <vio/task.h>
#include <vio/thread_pool.h>

#include "tessera/survey.h"

// Heights out of a point cloud that dewfall has converted. In the library tessera_dewfall, which is
// built with TESSERA_DEWFALL: dewfall's licence is the AGPL, and a program that links it is under that.
namespace tessera
{
struct dew_survey_config_t
{
  std::string url; // a .dew file, or anything else dewfall opens
  // The points are in metres of this zone of UTM, north of the equator.
  int utm_zone = 32;
};

// Opens it and looks how far it reaches. The loop and the pool outlive it. Destroying it waits for what
// is being read.
[[nodiscard]] vio::task_t<std::expected<std::unique_ptr<survey_t>, std::string>> open_dew_survey(vio::event_loop_t &loop, vio::thread_pool_t &pool, dew_survey_config_t config);

// Degrees to metres east and north, and back.
struct utm_t
{
  double east = 0;
  double north = 0;
};
[[nodiscard]] utm_t to_utm(lat_lon_t place, int zone) noexcept;
[[nodiscard]] lat_lon_t from_utm(utm_t place, int zone) noexcept;
} // namespace tessera
