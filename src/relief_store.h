#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <vio/cancellation.h>
#include <vio/event_loop.h>
#include <vio/task.h>
#include <vio/thread_pool.h>

#include "ground.h"
#include "jobs.h"
#include "terrain.h"
#include "tessera/quadtree.h"
#include "tessera/relief.h"
#include "tessera/survey.h"

namespace tessera
{
// What is made of a survey and of the world's terrain, and is on the GPU: the ground, by tiles of any zoom, and the buildings, by the
// map's most detailed tiles, whose outlines they are.
class relief_store_t
{
public:
  // Either of the two may be null. `changed` is called when something has come.
  relief_store_t(vio::event_loop_t &loop, gpu::device_t &device, survey_t *survey, tile_source_t *terrain, vio::thread_pool_t &pool, jobs_t &jobs, vio::cancellation_t &cancel, std::function<void()> changed);
  ~relief_store_t();
  relief_store_t(const relief_store_t &) = delete;
  relief_store_t &operator=(const relief_store_t &) = delete;

  // No ground is finer than this: it is what a scan of a few points a square metre has.
  static constexpr int zoom_most = 17;
  // Further out than this the highest mountain is a pixel or two.
  static constexpr int terrain_zoom_least = 5;

  struct ground_t
  {
    std::shared_ptr<const relief_t> shape;
    gpu::buffer_t vertices;
    gpu::buffer_t points;
    std::uint32_t plants = 0;
    std::uint32_t others = 0;
    std::uint32_t buildings = 0;
    std::uint64_t used = 0;
    std::uint64_t bytes = 0;
  };
  // The buildings of one of the map's tiles.
  struct site_t
  {
    // Kept, so that it can be made again when it was let go of.
    std::shared_ptr<const outlines_t> outlines;
    std::shared_ptr<const footprints_t> footprints;
    gpu::buffer_t vertices;
    gpu::buffer_t indices;
    std::uint32_t count = 0;
    height_range_t heights;
    bool ready = false;
    bool loading = false;
    std::uint64_t used = 0;
    std::uint64_t bytes = 0;
  };

  // Whether there may be heights in a tile.
  [[nodiscard]] bool reaches(tile_id_t tile) const noexcept;
  // Whether the survey has some of it, and so whether there may be buildings.
  [[nodiscard]] bool surveyed(tile_id_t tile) const noexcept;
  // Whether there may be any in a view of that zoom.
  [[nodiscard]] bool shows_at(double zoom) const noexcept;
  // One with those outlines is there from now on.
  void add_site(tile_id_t tile, outlines_t outlines);
  // What a frame shows, the nearest first; what is missing is loaded. Of the tiles from `site_zoom` on,
  // the ground waits for the outlines, to know a house from a tree, but in those `without`, which have
  // none. Says how many are missing.
  std::size_t want(std::uint64_t frame, std::span<const placed_tile_t> ground, int site_zoom, const std::function<bool(tile_id_t)> &without);
  // Let go of what was used longest ago. False if what the frame used is higher or lower than heights()
  // was: it may then lack something at its sides, and is to be drawn again.
  [[nodiscard]] bool trim(std::uint64_t frame);

  [[nodiscard]] ground_t *ground(tile_id_t tile) noexcept;
  // The nearest there is that holds it.
  [[nodiscard]] ground_t *ground_round(tile_id_t tile, tile_id_t &found) noexcept;
  // Of a tile that is shown: what is not there is loaded.
  [[nodiscard]] site_t *site(tile_id_t tile);
  // Metres; 0 where nothing is known.
  [[nodiscard]] double height(world_t world) noexcept;
  // Of what the last frame used and what has come since.
  [[nodiscard]] const height_range_t &heights() const noexcept;
  [[nodiscard]] const std::string &failure() const noexcept;
  [[nodiscard]] std::uint64_t bytes() const noexcept;
  void stop() noexcept;

private:
  vio::detached_task_t load_ground(tile_id_t tile, std::shared_ptr<const relief_t> parent, std::shared_ptr<const footprints_t> footprints);
  vio::detached_task_t load_site(tile_id_t tile);
  vio::detached_task_t ask_later(tile_id_t tile);
  void start(tile_id_t tile);
  void release(ground_t &tile);
  void release(site_t &tile);
  void raise(const height_range_t &by) noexcept;
  bool send(gpu::buffer_t &buffer, gpu::buffer_kind_t kind, std::span<const std::byte> bytes, std::uint64_t &count);
  void came();

  vio::event_loop_t &_loop;
  gpu::device_t &_device;
  survey_t *_survey;
  std::unique_ptr<terrain_t> _terrain;
  vio::thread_pool_t &_pool;
  jobs_t &_jobs;
  vio::cancellation_t &_cancel;
  std::function<void()> _changed;
  bounds_t _bounds;
  // The survey's points are not known to be ground or not, so it stands on the world's.
  bool _borrows = false;
  // The survey's ground of the first zoom is made on its own, that of the others from their parents'.
  int _first = 0;
  quadtree_t<ground_t> _ground;
  quadtree_t<site_t> _sites;
  std::unordered_set<tile_id_t> _busy;
  // What cannot be had of a file is not asked for again, for that does not get better; what cannot be
  // had of a server is, after a while.
  std::unordered_set<tile_id_t> _failed;
  std::unordered_map<tile_id_t, int> _times;
  int _loading = 0;  // of the survey's
  int _fetching = 0; // of the others'
  int _raising = 0;  // sites whose buildings are being made
  height_range_t _heights;
  bool _lacking = false; // whether the frame has ground that is not here, and so is drawn at 0
  // Where height() found the ground of a tile of the deepest zoom, by that tile: a frame asks for
  // thousands, close to each other. Empty again whenever there is other ground.
  struct found_t
  {
    tile_id_t place;
    tile_id_t at;
    const relief_t *shape = nullptr;
    bool known = false;
  };
  std::vector<found_t> _found;
  std::string _failure;
  std::uint64_t _bytes = 0;
  bool _stopped = false;
};
} // namespace tessera
