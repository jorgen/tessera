#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include <vio/cancellation.h>
#include <vio/error.h>
#include <vio/event_loop.h>
#include <vio/task.h>

#include "tessera/view.h"

namespace tessera
{
// Where tiles come from. Used from the loop's thread.
class tile_source_t
{
public:
  virtual ~tile_source_t() = default;
  // The deepest zoom there are tiles for; past it they are drawn larger.
  [[nodiscard]] virtual int zoom_most() const noexcept = 0;
  // The same of the one place that `tile` is. Not all sources go as deep everywhere; -1 is no tiles at all.
  [[nodiscard]] virtual vio::task_t<std::expected<int, vio::error_t>> zoom_most_at(tile_id_t tile, vio::cancellation_t *cancel);
  // A tile's bytes as they are in the format, not compressed. Empty where there is no such tile.
  [[nodiscard]] virtual vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t id, vio::cancellation_t *cancel) = 0;
};

struct http_source_config_t
{
  // {z}, {x} and {y} are replaced. The default is the OpenStreetMap Foundation's own service: read
  // operations.osmfoundation.org/policies/vector before making much use of it, and show
  // "© OpenStreetMap contributors" with the map.
  std::string url = "https://vector.openstreetmap.org/shortbread_v1/{z}/{x}/{y}.mvt";
  int zoom_most = 14;
  // What the program calls itself to the server, sent as X-Requested-With. That policy wants every
  // program to say, and vio's User-Agent is vio's own. Empty sends nothing.
  std::string application;
  // Where tiles are kept between runs, as long as the server says they may be. Empty for a
  // directory of the user's own.
  std::string cache_directory;
  std::uint64_t cache_bytes = 512u << 20;
};

// The heights of the ground everywhere, for map_config_t::terrain: the "Terrain Tiles" of the Registry of
// Open Data on AWS, PNGs whose colours are heights. They are put together from the open data of many, who
// are to be credited (README.md has the list). They have ground only: no buildings and no trees.
[[nodiscard]] http_source_config_t terrain_tiles();

// `over` where it has tiles, and `under` in all other places. Both outlive it.
[[nodiscard]] std::unique_ptr<tile_source_t> make_layered_source(tile_source_t &over, tile_source_t &under);

[[nodiscard]] std::unique_ptr<tile_source_t> make_http_source(vio::event_loop_t &loop, http_source_config_t config = {});
} // namespace tessera
