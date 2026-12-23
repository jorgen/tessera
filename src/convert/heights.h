#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vio/task.h>

#include "convert/zip.h"
#include "tessera/source.h"

namespace tessera::convert
{
struct heights_config_t
{
  std::vector<packed_file_t> files; // GeoTIFFs, all in one zone
  std::filesystem::path to;         // a file that is not there yet
  // Where the heights end they go over into those of the world, terrain_tiles() or the like, in so many
  // metres; so that nothing shows where one source gives way to the other.
  tile_source_t *world = nullptr;
  double over = 3000;
  std::string credit;
  int zoom_least = 6;
  int zoom_most = -1; // as fine as the heights are
  int parts = 8;      // of a metre, that heights are rounded to; half as many at each zoom further out
  int jobs = 4;       // at once; each takes up to half a gigabyte
  // Only what is between these two corners, the south-west one first.
  std::optional<std::pair<lat_lon_t, lat_lon_t>> within;
  std::function<void(const std::string &)> say; // how far it is
};

struct heights_report_t
{
  int zoom_most = 0;
  std::size_t files = 0;
  std::uint64_t tiles = 0;
  std::uint64_t contents = 0;
  std::uint64_t mixed = 0; // tiles with some of the world's in them
  std::uint64_t bytes = 0;
};

// Heights in a national grid made into tiles for map_config_t::terrain, in one file for open_archive().
[[nodiscard]] vio::task_t<std::expected<heights_report_t, std::string>> convert_heights(vio::event_loop_t &loop, heights_config_t config);
} // namespace tessera::convert
