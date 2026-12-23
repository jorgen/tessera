#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include <vio/event_loop.h>
#include <vio/task.h>

#include "tessera/geometry.h"
#include "tessera/style.h"

// In a browser there is one thread, which draws, and cutting up a tile takes it up to a third of a
// second. So it is done by Web Workers: each is a small program of its own, tile_worker.cpp, that is
// sent a tile's bytes and sends back its mesh.
namespace tessera
{
class tile_workers_t
{
public:
  explicit tile_workers_t(vio::event_loop_t &loop);
  ~tile_workers_t();
  tile_workers_t(const tile_workers_t &) = delete;
  tile_workers_t &operator=(const tile_workers_t &) = delete;

  // Null for a tile that cannot be read. Where no worker starts, or one breaks down, it is built
  // here and now: a slow map is better than none.
  [[nodiscard]] vio::task_t<std::shared_ptr<tile_mesh_t>> build(std::shared_ptr<const std::vector<std::byte>> data, std::shared_ptr<const style_t> style);

private:
  vio::event_loop_t &_loop;
  // The last style that was sent, as it was sent: tiles come by the dozen for one style.
  std::shared_ptr<const style_t> _style;
  std::vector<std::byte> _style_bytes;
};
} // namespace tessera
