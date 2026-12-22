# tessera

A vector tile map renderer on vio. `README.md` says what each header is for.

## Build and test

- `cmake -G Ninja -B build && cmake --build build && ./build/tessera_tests`. Windows: `vcvars64.bat`
  first.
- Dependencies are in `cmake/3rdPartyPackages.cmake`. After changing them:
  `cmdep -DTESSERA_BUILD_VIEWER=ON -DTESSERA_BUILD_TESTS=ON lock` (without the two, the lock leaves
  out vui and doctest). `-DCMDEP_SOURCE_DIR_VIO=<dir>` builds against a vio checkout.
- `src/shaders/map_spirv.h` is committed. After changing `map.slang`: configure with
  `-DTESSERA_FETCH_SLANG=ON` and build the target `tessera_shaders`. slangc's warning that the SPIR-V
  version is too old is expected: it is 1.0 on purpose.
- `TESSERA_VULKAN_VALIDATE=1` turns on Vulkan validation where the layer is installed. With
  `ghcr.io/jorgen/vio-ci`, install `vulkan-validationlayers` and set `VK_ICD_FILENAMES` to lavapipe's.
- The tests use no network (`test/tile_writer.h` writes their tiles); the GPU tests pass with a
  message where there is no Vulkan device.

## Rules of the code

- The map never draws. It makes buffers and hands `gpu::device_t` a list of `draw_t`; shaders,
  pipelines, memory and when something is really freed belong to the backend. Nothing outside
  `gpu/vulkan.h` and `src/gpu_vulkan.cpp` names Vulkan.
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
