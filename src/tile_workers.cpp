#include "tile_workers.h"

#include <coroutine>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <utility>

#include <emscripten.h>

#include "carry.h"

// clang-format off
// The workers of the page. A job goes to the one with the fewest, and what comes back is put in this
// module's memory, which the C++ side frees. `Module.tileWorker` is where the page says the
// worker's script is. A worker says when it is ready, since a message before that would be lost.
EM_JS(void, tessera_workers_start, (int count), {
  if (Module.tesseraWorkers) return;
  const all = Module.tesseraWorkers = [];
  const url = Module.tileWorker || 'tessera_worker.js';
  for (let i = 0; i < count; ++i) {
    const one = {jobs : new Map(), waiting : [], ready : false, worker : null};
    const failed = (what) => {
      console.warn('tessera: a tile worker stopped, so tiles are cut up in the page: ' + (what.message || what));
      const at = all.indexOf(one);
      if (at >= 0) all.splice(at, 1);
      if (one.worker) one.worker.terminate();
      const jobs = [...one.jobs.keys()];
      one.jobs.clear();
      for (const job of jobs) _tessera_tile_built(job, 0, 0, 0);
    };
    try {
      one.worker = new Worker(url);
    } catch (error) {
      failed(error);
      continue;
    }
    one.worker.onerror = (event) => {
      event.preventDefault();
      failed(event);
    };
    one.worker.onmessage = ({data}) => {
      if (data.ready) {
        one.ready = true;
        for (const [message, moved] of one.waiting) one.worker.postMessage(message, moved);
        one.waiting = [];
        return;
      }
      if (data.failed) return failed(data.failed);
      one.jobs.delete(data.job);
      if (!data.mesh) return _tessera_tile_built(data.job, 0, 0, 1);
      const mesh = new Uint8Array(data.mesh);
      const at = _malloc(mesh.length);
      HEAPU8.set(mesh, at);
      _tessera_tile_built(data.job, at, mesh.length, 1);
    };
    all.push(one);
  }
});

// False when there is no worker to send it to.
EM_JS(int, tessera_workers_send, (void *job, const void *tile, int tile_size, const void *style, int style_size), {
  const all = Module.tesseraWorkers;
  if (!all || all.length === 0) return 0;
  const one = all.reduce((a, b) => b.jobs.size < a.jobs.size ? b : a);
  const message = {job, tile : HEAPU8.slice(tile, tile + tile_size).buffer, style : HEAPU8.slice(style, style + style_size).buffer};
  const moved = [message.tile, message.style];
  one.jobs.set(job, true);
  if (one.ready) one.worker.postMessage(message, moved);
  else one.waiting.push([message, moved]);
  return 1;
});
// clang-format on

namespace tessera
{
namespace
{
// A tile that is out with a worker, awaited. It lives in the coroutine that waits for it.
struct job_t
{
  vio::event_loop_t &loop;
  std::span<const std::byte> tile;
  std::span<const std::byte> style;
  std::byte *mesh = nullptr;
  std::size_t size = 0;
  bool answered = false;
  std::coroutine_handle<> waiting;

  [[nodiscard]] bool await_ready() const noexcept
  {
    return false;
  }
  bool await_suspend(std::coroutine_handle<> handle)
  {
    waiting = handle;
    return tessera_workers_send(this, tile.data(), int(tile.size()), style.data(), int(style.size())) != 0;
  }
  void await_resume() const noexcept
  {
  }
};
} // namespace

tile_workers_t::tile_workers_t(vio::event_loop_t &loop)
  : _loop(loop)
{
  tessera_workers_start(2);
}

// The workers stay with the page: it has one map, and they are gone when it is.
tile_workers_t::~tile_workers_t() = default;

vio::task_t<std::shared_ptr<tile_mesh_t>> tile_workers_t::build(std::shared_ptr<const std::vector<std::byte>> data, std::shared_ptr<const style_t> style)
{
  if (_style != style)
  {
    carry::writer_t writer;
    writer(*style);
    _style_bytes = std::move(writer.bytes);
    _style = style;
  }
  job_t job{.loop = _loop, .tile = *data, .style = _style_bytes, .waiting = {}};
  co_await job;
  auto mesh = std::make_shared<tile_mesh_t>();
  bool whole = false;
  if (job.mesh)
  {
    carry::reader_t reader({job.mesh, job.size});
    reader(*mesh);
    whole = reader.finished();
    std::free(job.mesh);
  }
  if (whole)
    co_return mesh;
  if (job.answered && !job.mesh)
    co_return nullptr;
  auto built = build_tile(*data, *style);
  if (!built)
    co_return nullptr;
  *mesh = std::move(*built);
  co_return mesh;
}
} // namespace tessera

// `answered` is false when the worker is no more.
extern "C" EMSCRIPTEN_KEEPALIVE void tessera_tile_built(void *job, void *mesh, int size, int answered)
{
  auto &done = *static_cast<tessera::job_t *>(job);
  done.mesh = static_cast<std::byte *>(mesh);
  done.size = std::size_t(size);
  done.answered = answered != 0;
  // From the loop, as everything else that comes in is.
  done.loop.run_in_loop([handle = done.waiting] { handle.resume(); });
}
