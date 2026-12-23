# tessera

A vector tile map renderer on vio. `README.md` says what each header is for.

## Build and test

- `cmake -G Ninja -B build && cmake --build build && ./build/tessera_tests`. Windows: `vcvars64.bat`
  first.
- Dependencies are in `cmake/3rdPartyPackages.cmake`. After changing them:
  `cmdep -DTESSERA_BUILD_VIEWER=ON -DTESSERA_BUILD_TESTS=ON lock` (without the two, the lock leaves
  out vui and doctest). `-DCMDEP_SOURCE_DIR_VIO=<dir>` builds against a vio checkout.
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

## Known

- vio e090d73 submits a socket's wait to Windows only when it polls, but with a host wait (vui)
  blocks before it polls, so a download stands still. The viewer wakes the loop while tiles are
  missing (`keep_loading`). `docs/vio-host-wait.patch` is the fix for vio; once the pin has it,
  remove both.
