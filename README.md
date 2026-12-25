# tessera

**[See it in your browser: tessera.limilind.com](https://tessera.limilind.com)** (needs WebGPU)

Downloads OpenStreetMap vector tiles and draws a map from them on the GPU.

![The viewer over Oslo, turned](docs/viewer.png)

```bash
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
./build/tessera_viewer 59.9115 10.7450 13.5
./build/tessera_snapshot oslo.ppm 59.9115 10.7450 14 1200 900
./build/tessera_snapshot dark.ppm 59.9115 10.7450 14 1200 900 1 0 fjord-dark
```

On Windows run `vcvars64.bat` first. Go and, on Windows, NASM have to be on `PATH`, for vio's
BoringSSL. Everything else is fetched by [cmake-dep](https://github.com/jorgen/cmake-dep).

In the viewer: drag to move, wheel to zoom, drag with the right button to turn, and up and down to
lean back; the button `3D` does that too.

## Heights

![The mountains round Geiranger](docs/hills.png)

The whole world has its hills, from [Terrain Tiles](https://registry.opendata.aws/terrain-tiles/): pictures
whose colours are heights, some 10 to 30 metres from one to the next, and coarser in places. They are of
the ground alone. What is below the sea is drawn at 0, and so is the little land that is, such as round
the Dead Sea. `TESSERA_TERRAIN` takes another URL of such pictures, or `none` for a level world.

They are put together from the data of many, who are to be credited: `web/credits.html` names them, and
is what the page links to.

### A country's own

Many countries give away better heights of their own. `tessera_heights` makes them into tiles, all in one
[PMTiles](https://github.com/protomaps/PMTiles) file, which goes before the world's where it has any:

```bash
./build/tessera_heights --credit "© Kartverket" DTM10_UTM33.zip norway.pmtiles
TESSERA_HEIGHTS=norway.pmtiles ./build/tessera_viewer 62.105 7.12 11.5
```

It reads GeoTIFFs of 32-bit floating point in a UTM zone, or a zip of them as it was downloaded; that one
is all of Norway at 10 metres, from [høydedata.no](https://hoydedata.no). Towards the end of what there is
the heights go over into the world's, so no edge shows. `--within` does a part of it, to try.

For the web, put the tiles where objects are kept, each as one of its own, with a manifest and an index:

```bash
./build/tessera_heights copy norway.pmtiles "s3://bucket/norway?region=eu-north-1"
TESSERA_HEIGHTS=https://bucket.s3.eu-north-1.amazonaws.com/norway ./build/tessera_viewer
```

`--resume` goes on with a copy that was stopped. What was put there never changes, so browsers may keep it;
newer heights go to another name. A page has the address built in: `-DTESSERA_WEB_HEIGHTS=<address>`. The
store has to allow the page's address (CORS). `TESSERA_HEIGHTS` may be `s3://` too, to read what is not public.

### Buildings and trees

![Oslo with its hills, buildings and trees](docs/heights.png)

Where there is a point cloud, such as a laser scan from the air, that goes before the world's heights
and over into them at its end. The buildings of the map are raised to the points in them, with the
slopes and levels of their roofs where there is about a point or more to the square metre, and trees
are the points themselves.
[dewfall](https://github.com/jorgen/dewfall) stores the points and is left out unless it is asked for:
it is under the AGPL, and so is a program that links it, while tessera itself is not.

```bash
cmake -B build -DTESSERA_DEWFALL=ON && cmake --build build
dew convert scan.laz -o scan.dew     # dewfall's own tool
TESSERA_DEW=scan.dew TESSERA_UTM=32 ./build/tessera_viewer 59.9115 10.7450 15
```

The points are to be in metres of a UTM zone north of the equator, `TESSERA_UTM`, and best classified: at
the least, what is ground. If none of them is, as in clouds made of photographs, the houses and trees
stand on the world's hills instead. `TESSERA_DEW_CREDIT` is whom the viewer thanks for them. The last button
goes from buildings to the bare points, the hills alone and a level map. Heights from anywhere else
are a class of your own under `survey_t`. A browser has the world's hills, and no point clouds yet.

## In a browser

The same viewer, drawn with WebGPU. With [emsdk](https://github.com/emscripten-core/emsdk) 7.0.1
active:

```bash
emcmake cmake -G Ninja -B build-web -DCMAKE_BUILD_TYPE=Release
cmake --build build-web
python -m http.server -d build-web/site
```

`build-web/site` is the whole of it: plain files that any web host can serve, with no headers of
its own to set. On a phone one finger moves the map and two zoom and turn it. The address keeps the
place: `#zoom/latitude/longitude`, and after that the degrees it is turned and those it leans back.

[tessera.limilind.com](https://tessera.limilind.com) is this page, with Norway's heights, in an image
with a small server of its own (`web/Dockerfile`, `web/server`). `.github/workflows/deploy.yml` builds
it from every push to `master` that changes it. Another host only has to have HTTPS: a browser has
WebGPU nowhere else but on localhost.

What it does less well than the program: it has the letters of DejaVu Sans only (Latin, Greek,
Cyrillic and some more), so names in others are left out, and tiles are kept by the browser's own
cache.

## How it works

`docs/how-it-draws/index.html` shows it in pictures, from start-up to the screen. Open it in a browser.

## What is in it

| | |
|---|---|
| `tessera/gpu/gpu.h` | The GPU as the map sees it: buffers, textures, targets and a list of draws. Beside it is a header for each implementation: `vulkan.h`, `gl.h`, `d3d11.h`, `d3d12.h`, `metal.h` and, in a browser, `webgpu.h`. The Metal one has not been compiled on a Mac yet. |
| `tessera/quadtree.h` | Which tiles a view needs, and what stands in for one that has not come. |
| `tessera/source.h` | Tiles over HTTPS on [vio](https://github.com/jorgen/vio), with a cache on disk. |
| `tessera/mvt.h`, `geometry.h` | A vector tile, read, and made into triangles and line segments on a worker thread; in a browser, in one of two Web Workers. |
| `tessera/style.h` | What is drawn and how, as data. Two looks for the Shortbread schema, each light and dark: `fjord`, the default, and the plainer `shortbread`. |
| `tessera/text.h`, `labels.h` | Names: HarfBuzz, distance fields from FreeType's outlines, and which of them there is room for. |
| `tessera/survey.h`, `relief.h` | Where heights come from, and the hills, buildings and trees made of them. `dew_survey.h` is dewfall's. |
| `tessera/map.h` | All of it together: `map->render(target, view)`. |

The library needs vio and no window. [vui](https://github.com/jorgen/vui) is only used by the
viewer, which lends vui its device and shows the map as a texture.

`TESSERA_API=vulkan|gl|d3d11|d3d12|metal` picks what the viewer, the snapshot and the tests draw with.
What the drivers have to say is printed with `TESSERA_VULKAN_VALIDATE=1`, `TESSERA_GL_DEBUG=1` or
`TESSERA_D3D_DEBUG=1`; `TESSERA_D3D11_WARP=1` and `TESSERA_D3D12_WARP=1` use Windows' software GPU.

## The tiles

They come from OpenStreetMap's own server unless told otherwise. Its
[policy](https://operations.osmfoundation.org/policies/vector/) asks that a program shows
"© OpenStreetMap contributors", says what it is, keeps what it has fetched, and does not download
in bulk. The viewer shows the first and the cache does the third. For the second, set
`TESSERA_APPLICATION` (`http_source_config_t::application`), which is sent as `X-Requested-With`;
it is empty by default, and vio's `User-Agent` is always `vio-http/0.1`. `TESSERA_TILES` takes
another URL with `{z}`, `{x}` and `{y}` in it; the styles expect the Shortbread schema.
