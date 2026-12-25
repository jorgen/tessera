# tessera

A vector tile map renderer on vio. `README.md` says what each header is for.

## Build and test

- `cmake -G Ninja -B build && cmake --build build && ./build/tessera_tests`. Windows: `vcvars64.bat`
  first.
- Dependencies are in `cmake/3rdPartyPackages.cmake`. `cmdep update vui` moves vui to its newest
  commit (`cmdep update <name> <version>` for an archive), and the lock with it. After changing the
  file by hand: `cmdep lock`; it knows its options. `-DCMDEP_SOURCE_DIR_VIO=<dir>` builds against a vio checkout.
- The shaders are one source, `src/shaders/map.slang`; what it compiles to for each API is committed
  as `src/shaders/map_*.h`. After changing it: configure with `-DTESSERA_FETCH_SLANG=ON` and build the
  target `tessera_shaders`, on Windows, since only it can make `map_dxbc.h`. Two branches that both
  changed the shader merge `map.slang` and make the headers again. slangc's warning that the SPIR-V
  version is too old is expected: it is 1.0 on purpose.
- `TESSERA_API=vulkan|gl|d3d11|d3d12|metal` picks the backend for the viewer, the snapshot and the
  tests; without it the GPU tests run on every one this build has.
- `TESSERA_VULKAN_VALIDATE=1` turns on Vulkan validation where the layer is installed. With
  `ghcr.io/jorgen/vio-ci`, install `vulkan-validationlayers` and set `VK_ICD_FILENAMES` to lavapipe's.
- `TESSERA_GL_DEBUG=1` prints what the GL driver has to say. The Metal backend has never been compiled
  on a Mac: only against declarations written by hand.
- `tessera_bench <folder of cached tiles>` measures building tiles, frames on the CPU and the GPU,
  travelling and memory; name some of them after the folder to run only those. Two builds that make
  the same of every tile print the same hash. Compare minimums, and alternate the two builds.
- The tests use no network (`test/tile_writer.h` writes their tiles); the GPU tests pass with a
  message where there is no Vulkan device.

## Rules of the code

- The map never draws. It makes buffers and hands `gpu::device_t` a list of `draw_t`; shaders,
  pipelines, memory and when something is really freed belong to the backend. A backend is
  `gpu/<api>.h` and `src/gpu_<api>.cpp`; nothing else but `gpu_api.cpp` and the viewer's
  `viewer_gpu.cpp` knows which there are.
- A transient buffer is good for the next `render()` and no other.
- Geometry is in tile units (8192 a side). The matrix of each tile is worked out in doubles on the
  CPU, so nothing large reaches a float.
- `style_t::shapes` decides what geometry a tile gets, so changing it builds every tile again;
  `layers` is only paint. Two styles with the same shapes and labels share their tiles
  (`same_tiles`).
- Only vio's public API, as in vui.

## Leant back, and with heights

- A flat map with no survey is one `render()`, as before. Else `map.cpp` draws it flat into two to four
  pictures (`src/ground.h`), each a strip of the ground that is finer the nearer it is, and lays those
  on the ground in a scene (`gpu::scene_draw_t`). So a layer of a style never knows that it is leant,
  and a level picture's zoom is the view's: only its `scale` is its own.
- The ground is drawn once for each picture with the same vertices, the furthest first. That relies on
  equal depths passing the test.
- Heights are metres; a pixel is `view_t::metre_pixels()` of them. `view_t::ground` is the program's
  to set, from `map_t::height`: the camera goes round a place that high.
- The world's heights (`map_config_t::terrain`) are any `tile_source_t` of "terrarium" PNGs, read by
  `src/terrain.cpp`; FreeType's zlib unpacks them. A tile of ground takes them from the picture two zooms
  further out. With no survey in it a tile needs no parent, so those load in any order.
- `make_layered_source` puts a country's own (`archive.h`, a PMTiles file) before the world's. How deep the
  tiles go then differs from place to place, so `terrain_t` asks `zoom_most_at` first, and takes all of one
  tile of ground from one zoom. The archive has to have mixed the world's in where it ends: the two only
  meet without an edge because its outermost tiles are the world's at their sides.
- An archive has two layouts with one index (`src/pmtiles.h`): a PMTiles file on a disk, read in parts, and in
  an object store a `manifest`, `index/` and `data/`, an object for each tile, read whole, as dewfall does.
  Only the manifest may ever change; it is written last.
- `src/convert` makes such files (`tools/heights.cpp`), in a library of its own that no map needs. It needs
  some 3 GB with 6 jobs. Windows' headers define `near` and `far`.
- `relief_store_t::heights()` is of the last frame's tiles only. `map.cpp` adds the middle of the view
  (`heights_in`): without that, mountains above the camera could be all that is known, and nothing is seen.
- `survey_t` is all the core knows of a point cloud. Dewfall is in `src/dewfall` alone, behind
  `TESSERA_DEWFALL`, for its licence. `TESSERA_BUILD_TESTS` tests the core with a survey of its own.
- A survey's tile of ground is made from its parent's, so they load from the coarsest down. From the map's
  deepest zoom on it also waits for the outlines of the houses, to know a roof from a tree: most scans
  tell only the ground apart.
- One that tells nothing apart (`survey_t::has_ground`, points matched from photographs) stands on the world's
  ground at every zoom, and waits for it. What is high and in no outline is then a tree, bridges too.
- A roof (`src/roof.h`) is a few planes through a building's points and a tree of lines that cut its plan between
  them: where two planes meet, or along the walls' directions for a step. A line cuts only the parts that have a
  change of plane along it, and then the planes of all parts are chosen together (`choose`): a metre of edge costs
  as much as some of the roof not fitting, more if it is a step. That is what keeps slivers and slanting cuts out;
  `edge_cost` and `step_cost` trade them for dormers. It takes nearly all of a scan's points, so only
  `raises_most` tiles of buildings are made at once.
- A level of dewfall's tree is thinned to a grid of 2^(level - 9) of the file's steps, so the level for a tile
  is calculated (`level_of`), never judged by counting points: a scan is close in one place and not in another.
- dewfall 3c0b3da gives nothing for a branch of its tree with no coarser copy, and no error. So
  `dew_survey.cpp` asks a finer level for the parts of a tile that come back empty.

## In a browser

- With emsdk active: `emcmake cmake -G Ninja -B build-web -DCMAKE_BUILD_TYPE=Release`, build, and
  serve `build-web/site`. `-DCMAKE_EXE_LINKER_FLAGS=-sASSERTIONS=2` in a build of its own finds what a
  release build passes over.
- There is one thread and nothing may wait: no pthreads, since those need headers a plain host does
  not send. `main()` returns before the loop runs, so what the loop's first function needs is copied
  into it, not referred to.
- Tiles are cut up in two Web Workers (`src/tile_workers.cpp`), each running `src/tile_worker.cpp`, a
  small program of its own. The style goes in and the mesh comes out as bytes, written by
  `src/carry.h`. It names every field of what it carries, so a field added to `layer_t`,
  `label_t` or the like does not compile for the web, nor in `test_carry.cpp`, until it is there too.
  A worker that cannot start leaves its work to the page.
- `web/fonts` are DejaVu Sans, cut down (`fonts-license.txt`). `text.cpp` finds them where Linux has them.
