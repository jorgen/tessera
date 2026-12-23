#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>

#include <vio/event_loop.h>
#include <vio/task.h>

#include "tessera/gpu/gpu.h"
#include "tessera/source.h"
#include "tessera/style.h"
#include "tessera/survey.h"
#include "tessera/view.h"

namespace tessera
{
// What is shown of the heights.
enum class relief_look_t : std::uint8_t
{
  none,   // the map as if there were no heights
  ground, // hills, and nothing on them
  solid,  // buildings with walls, and the rest as points
  points, // all that stands on the ground as the points that were measured
};

struct map_config_t
{
  style_t style = fjord_light();
  // The ground of the whole world, such as make_http_source(loop, terrain_tiles()), or null. A survey
  // goes before it where there is one. Both outlive the map.
  tile_source_t *terrain = nullptr;
  survey_t *survey = nullptr;
  relief_look_t relief = relief_look_t::solid;
  int loads_most = 6;
  // Tiles that are not shown are kept until the ones there are take this much of the GPU's memory.
  std::uint64_t gpu_bytes = 256u << 20;
  // How much is sent to the GPU in one frame, so that many tiles arriving at once are some frames
  // rather than one long one. At least one tile is.
  std::uint64_t upload_bytes = 8u << 20;
};

// Where a frame's time on the CPU went, in seconds.
struct frame_times_t
{
  double tiles = 0;  // which are wanted, and what stands in
  double upload = 0; // tiles that arrived, to the GPU
  double draws = 0;
  double labels = 0;
  double render = 0; // the device's
};

struct frame_t
{
  std::size_t wanted = 0;  // tiles the view shows
  std::size_t missing = 0; // of those, how many are not here yet
  std::size_t tiles = 0;   // drawn, in the place of the missing ones too
  std::size_t draws = 0;
  std::size_t labels = 0;
  std::size_t kept = 0; // tiles on the GPU
  std::uint64_t gpu_bytes = 0;
  std::uint32_t failed = 0; // loads so far that failed
  std::uint32_t built = 0;  // tiles made so far
  // Of a map with heights or that is leant back.
  std::size_t pictures = 0;
  std::size_t scene_draws = 0;
  std::size_t missing_relief = 0; // tiles of heights and buildings that are not here yet; not in `missing`
  std::uint64_t relief_bytes = 0;
  frame_times_t times;
};

// A map: it finds the tiles a view needs, loads them, and draws what it has. Used from the loop's
// thread. The loop, the device and the source outlive it.
class map_t
{
public:
  static std::expected<std::unique_ptr<map_t>, std::string> create(vio::event_loop_t &loop, gpu::device_t &device, tile_source_t &source, map_config_t config = {});
  // After close() has finished.
  ~map_t();
  map_t(const map_t &) = delete;
  map_t &operator=(const map_t &) = delete;

  // Draw `view` into `target`, which is view.size large, with the tiles there are, and start
  // loading those that are missing. on_change says when it is worth drawing again: until then, the
  // same view into the same target as last time is left as it is, so nobody else draws into it.
  [[nodiscard]] std::expected<frame_t, std::string> render(gpu::target_t target, const view_t &view);
  // Called when a tile has arrived: the last picture is out of date.
  void on_change(std::function<void()> changed);

  // Which tile failed to load last, and why; empty if none has. It is asked for again after a while.
  [[nodiscard]] const std::string &last_failure() const noexcept;

  // Another look. Tiles are kept where same_tiles() says they can be.
  void set_style(style_t style);
  void set_relief(relief_look_t look);
  // How high the ground is, metres, as well as is known: 0 where it is not. For view_t::ground.
  [[nodiscard]] double height(world_t world) const;

  // Stop loading, and wait for what cannot be stopped. Before the map goes.
  [[nodiscard]] vio::task_t<void> close();

private:
  map_t();
  struct impl_t;
  std::unique_ptr<impl_t> _impl;
};
} // namespace tessera
