#pragma once

#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <vio/cancellation.h>
#include <vio/error.h>
#include <vio/event_loop.h>
#include <vio/task.h>
#include <vio/thread_pool.h>

#include "tessera/quadtree.h"
#include "tessera/relief.h"
#include "tessera/source.h"

// The ground of the whole world, out of pictures whose colours are heights ("terrarium" tiles).
namespace tessera
{
// Such a picture is so many pixels each way.
constexpr int terrain_side = 256;

// Its heights by rows from the north, metres. What is under the sea is at 0, and so is dry land that is
// lower than that: the pictures do not tell one from the other.
[[nodiscard]] std::expected<std::vector<float>, std::string> read_terrain(std::span<const std::byte> png);

// Pictures as they are asked for, and those of late. Used from the loop's thread.
class terrain_t
{
public:
  terrain_t(vio::event_loop_t &loop, tile_source_t &source, vio::thread_pool_t &pool);

  // The ground of a tile and a little round it, from the pictures two zooms further out, whose pixels
  // are as large as its cells: so one of those is enough for sixteen tiles.
  [[nodiscard]] vio::task_t<std::expected<std::shared_ptr<const land_t>, vio::error_t>> land(tile_id_t tile, vio::cancellation_t *cancel);

private:
  using heights_t = std::shared_ptr<const std::vector<float>>;
  struct picture_t
  {
    heights_t heights; // null until it is here
    std::string why;   // it will not be
    std::vector<std::coroutine_handle<>> waiting;
    std::uint64_t used = 0;
  };
  // One that is here or on its way.
  std::shared_ptr<picture_t> picture(tile_id_t tile, vio::cancellation_t *cancel);
  vio::detached_task_t load(tile_id_t tile, std::shared_ptr<picture_t> into, vio::cancellation_t *cancel);
  void trim();

  vio::event_loop_t &_loop;
  tile_source_t &_source;
  vio::thread_pool_t &_pool;
  std::unordered_map<tile_id_t, std::shared_ptr<picture_t>> _pictures;
  std::uint64_t _clock = 0;
};
} // namespace tessera
