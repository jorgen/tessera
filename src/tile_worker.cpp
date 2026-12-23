// The program of a Web Worker: it cuts up the tiles that tile_workers.cpp sends it. It is a module of
// its own, with a memory of its own, so a page needs none of the headers that shared memory does.

#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include <emscripten.h>

#include "carry.h"
#include "tessera/geometry.h"
#include "tessera/style.h"

namespace
{
std::vector<std::byte> built;
} // namespace

// The mesh is in `built` until the next one. 0 for a tile or a style that cannot be read.
extern "C" EMSCRIPTEN_KEEPALIVE int tessera_build(const std::byte *tile, int tile_size, const std::byte *style_bytes, int style_size)
{
  built.clear();
  tessera::style_t style;
  tessera::carry::reader_t reader({style_bytes, std::size_t(style_size)});
  reader(style);
  if (!reader.finished())
    return 0;
  const auto mesh = tessera::build_tile({tile, std::size_t(tile_size)}, style);
  if (!mesh)
    return 0;
  tessera::carry::writer_t writer;
  writer.bytes = std::move(built);
  writer.bytes.reserve(mesh->gpu_bytes() + (std::size_t(64) << 10));
  writer(*mesh);
  built = std::move(writer.bytes);
  return int(built.size());
}

extern "C" EMSCRIPTEN_KEEPALIVE const std::byte *tessera_built()
{
  return built.data();
}

// clang-format off
EM_JS(void, take_jobs, (), {
  self.onmessage = ({data}) => {
    const tile = new Uint8Array(data.tile);
    const style = new Uint8Array(data.style);
    const at = _malloc(tile.length + style.length);
    HEAPU8.set(tile, at);
    HEAPU8.set(style, at + tile.length);
    const size = _tessera_build(at, tile.length, at + tile.length, style.length);
    _free(at);
    const from = _tessera_built();
    const mesh = size > 0 ? HEAPU8.slice(from, from + size).buffer : null;
    self.postMessage({job : data.job, mesh}, mesh ? [mesh] : []);
  };
  self.postMessage({ready : true});
});
// clang-format on

int main()
{
  take_jobs();
  return 0;
}
