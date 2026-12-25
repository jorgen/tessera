#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <vector>

#include <vio/cancellation.h>
#include <vio/error.h>
#include <vio/task.h>

#include "tessera/view.h"

// Where heights come from: a laser scan, as points. The map makes the ground, the buildings and the
// trees of them (relief.h), and knows nothing of the format they are kept in.
namespace tessera
{
enum class sample_kind_t : std::uint8_t
{
  ground,
  plant,
  building,
  other, // and what is not known
};

// One point of a scan, in units of the tile it was asked for; it may be a little outside.
struct sample_t
{
  float x = 0;
  float y = 0;
  float z = 0; // metres
  sample_kind_t kind = sample_kind_t::other;
  std::uint8_t shade = 128; // how much light it threw back, against others of the same scan
};

// A part of the world.
struct bounds_t
{
  world_t low;  // its north-west corner
  world_t high; // its south-east one
};

// Used from the loop's thread.
class survey_t
{
public:
  virtual ~survey_t() = default;
  // Where there are points, about. Towards the end of it the ground becomes what it is outside.
  [[nodiscard]] virtual bounds_t bounds() const noexcept = 0;
  // Whether any points are known to be the ground's. Those that are made of photographs are only the top of all
  // there is, and nobody told one from another: then the ground is that of the world's heights, if there are any.
  [[nodiscard]] virtual bool has_ground() const noexcept
  {
    return true;
  }
  // At most about `most` points of a tile and of `margin` of its units round it, spread evenly:
  // fewer are asked for to see it from far away.
  [[nodiscard]] virtual vio::task_t<std::expected<std::vector<sample_t>, vio::error_t>> sample(tile_id_t tile, double margin, std::size_t most, vio::cancellation_t *cancel) = 0;
};
} // namespace tessera
