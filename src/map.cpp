#include "tessera/map.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <optional>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <vio/cancellation.h>
#include <vio/operation/sleep.h>
#include <vio/operation/work.h>
#include <vio/thread_pool.h>

#include "ground.h"
#include "jobs.h"
#include "relief_store.h"
#include "tessera/geometry.h"
#include "tessera/labels.h"
#include "tessera/quadtree.h"
#include "tessera/text.h"
#if defined(__EMSCRIPTEN__)
#include "tile_workers.h"
#endif

namespace tessera
{
namespace
{
// A tile on the GPU.
struct tile_t
{
  gpu::buffer_t vertices;
  gpu::buffer_t indices;
  gpu::buffer_t segments;
  std::vector<range_t> shapes;
  std::vector<tile_label_t> labels;
  std::uint64_t bytes = 0;
  std::uint64_t used = 0; // the last frame that drew or wanted it
};

struct arrival_t
{
  tile_id_t id;
  std::shared_ptr<tile_mesh_t> mesh;
};
} // namespace

struct map_t::impl_t
{
  impl_t(vio::event_loop_t &loop_, gpu::device_t &device_, tile_source_t &source_, map_config_t config_)
    : loop(loop_)
    , device(device_)
    , source(source_)
    , config(std::move(config_))
    , style(std::make_shared<const style_t>(std::move(config.style)))
    , pool(std::clamp(std::thread::hardware_concurrency() / 2, 1u, std::uint32_t(std::max(1, config.loads_most))))
  {
  }

  vio::event_loop_t &loop;
  gpu::device_t &device;
  tile_source_t &source;
  map_config_t config;
  // Shared with the workers: a tile is cut up for the style there was when it was asked for.
  std::shared_ptr<const style_t> style;
  std::unique_ptr<text_engine_t> text;
  gpu::texture_t glyphs;
  std::function<void()> changed;

  quadtree_t<tile_t> tiles;
  std::uint64_t tile_bytes = 0;
  std::uint64_t frame = 0;

  // What the last picture shows and where it is, while nothing has come that would change it.
  struct shown_t
  {
    gpu::target_t target;
    view_t view;
    frame_t frame;
  };
  std::optional<shown_t> shown;

  std::vector<pinned_t> pinned; // the names along the streets of the last picture

  std::vector<placed_tile_t> wanted;
  std::deque<arrival_t> arrived; // built, and not yet sent to the GPU
  // From when a tile is asked for until it is in `tiles`, or may be asked for again.
  std::unordered_set<tile_id_t> busy;
  std::unordered_map<tile_id_t, int> failures;
  std::uint32_t failed = 0;
  std::string failure;
  std::uint32_t tiles_made = 0;
  // Goes up with every style that needs other tiles: what was asked for before is dropped.
  std::uint32_t epoch = 0;

  int loading = 0; // counts against loads_most
  jobs_t jobs;     // what close() waits for: coroutines, and calls the loop has yet to make
  bool closing = false;
  vio::cancellation_t cancel;
#if defined(__EMSCRIPTEN__)
  tile_workers_t workers{loop}; // the pool has no threads there
#endif

  // A scene: the pictures laid on the ground, by how near they are.
  struct canvas_t
  {
    gpu::target_t target;
    gpu::extent_t size;
  };
  std::vector<canvas_t> canvases;
  // The ground where nothing is known of it, and the triangles of every other.
  gpu::buffer_t level_vertices, level_indices, relief_triangles;
  std::uint32_t relief_index_count = 0;

  vio::thread_pool_t pool;                // last, so that its threads are gone before anything they use
  std::unique_ptr<relief_store_t> relief; // but for this, which only starts them

  // Start on what is wanted and not here, the nearest to the middle first. What was wanted and no
  // longer is was never started, so a quick pan does not leave a queue behind it.
  void load_more()
  {
    for (const auto &[id, wrap] : wanted)
    {
      if (closing || loading >= config.loads_most)
        return;
      if (!tiles.find(id) && !busy.contains(id))
        load(id);
    }
  }

  vio::detached_task_t load(tile_id_t id)
  {
    busy.insert(id);
    ++loading;
    jobs.start();
    const auto mine = epoch;
    const auto look = style;
    std::shared_ptr<tile_mesh_t> mesh;
    std::string why;
    auto bytes = co_await source.fetch(id, &cancel);
    if (bytes && !closing)
    {
      const auto data = std::make_shared<const std::vector<std::byte>>(std::move(*bytes));
#if defined(__EMSCRIPTEN__)
      mesh = co_await workers.build(data, look);
      if (!mesh)
        why = "a tile that cannot be read";
#else
      std::vector<std::function<std::expected<std::shared_ptr<tile_mesh_t>, vio::error_t>()>> work;
      work.emplace_back(
        [data, look]() -> std::expected<std::shared_ptr<tile_mesh_t>, vio::error_t>
        {
          auto built = build_tile(*data, *look);
          if (!built)
            return std::unexpected(vio::error_t{.code = -1, .msg = built.error()});
          return std::make_shared<tile_mesh_t>(std::move(*built));
        });
      auto built = co_await vio::schedule_work<std::shared_ptr<tile_mesh_t>>(loop, pool, std::move(work));
      if (built.front())
        mesh = std::move(*built.front());
      else
        why = built.front().error().msg;
#endif
    }
    else if (!bytes)
    {
      why = bytes.error().msg;
    }
    --loading;
    // For another style too: its tiles could not be asked for while these were on their way.
    load_more();
    if (mine == epoch && !closing)
    {
      if (mesh)
      {
        failures.erase(id);
        ++tiles_made;
        arrived.push_back({id, std::move(mesh)});
        if (changed)
          changed();
      }
      else
      {
        ++failed;
        failure = std::format("{}/{}/{}: {}", id.z, id.x, id.y, why);
        // Asked for again after a while, longer each time.
        const int times = std::min(failures[id]++, 6);
        (void)co_await vio::sleep(loop, std::chrono::seconds(1 << times), &cancel);
        if (mine == epoch && !closing)
        {
          busy.erase(id);
          load_more();
        }
      }
    }
    jobs.finish();
  }

  void release(tile_t &tile)
  {
    device.destroy(tile.vertices);
    device.destroy(tile.indices);
    device.destroy(tile.segments);
    tile_bytes -= tile.bytes;
  }

  std::expected<void, std::string> upload(arrival_t &arrival)
  {
    auto &mesh = *arrival.mesh;
    if (relief && arrival.id.z == source.zoom_most())
      relief->add_site(arrival.id, std::move(mesh.outlines));
    tile_t tile{.vertices = {}, .indices = {}, .segments = {}, .shapes = std::move(mesh.shapes), .labels = std::move(mesh.labels), .bytes = mesh.gpu_bytes(), .used = frame};
    const auto make = [&](gpu::buffer_t &buffer, gpu::buffer_kind_t kind, std::span<const std::byte> data) -> std::expected<void, std::string>
    {
      if (data.empty())
        return {};
      auto made = device.create_buffer(kind, data);
      if (!made)
        return std::unexpected(made.error());
      buffer = *made;
      return {};
    };
    tile_bytes += tile.bytes;
    auto sent = make(tile.vertices, gpu::buffer_kind_t::vertex, gpu::bytes_of(mesh.vertices));
    if (sent)
      sent = make(tile.indices, gpu::buffer_kind_t::index, gpu::bytes_of(mesh.indices));
    if (sent)
      sent = make(tile.segments, gpu::buffer_kind_t::vertex, gpu::bytes_of(mesh.segments));
    if (!sent)
    {
      release(tile);
      return sent;
    }
    tiles.insert(arrival.id, std::move(tile));
    return {};
  }

  std::expected<void, std::string> upload_arrived()
  {
    std::uint64_t sent = 0;
    while (!arrived.empty() && (sent == 0 || sent + arrived.front().mesh->gpu_bytes() <= config.upload_bytes))
    {
      auto arrival = std::move(arrived.front());
      arrived.pop_front();
      busy.erase(arrival.id);
      // Counted as something even when it is empty, so that a run of those ends as well.
      sent += arrival.mesh->gpu_bytes() + 1;
      if (auto ok = upload(arrival); !ok)
        return ok;
    }
    if (!arrived.empty())
      ask_again(); // the rest next frame
    return {};
  }

  // For another frame, which something has to ask for. close() waits for this too: it is about the
  // map, and the map may go before the loop comes to it.
  void ask_again()
  {
    jobs.start();
    loop.run_in_loop(
      [this]
      {
        if (changed)
          changed();
        jobs.finish();
      });
  }

  // Let go of what was used longest ago, never of what this frame used.
  void trim()
  {
    if (tile_bytes <= config.gpu_bytes)
      return;
    std::vector<std::pair<std::uint64_t, tile_id_t>> old;
    tiles.each(
      [&](tile_id_t id, const tile_t &tile)
      {
        if (tile.used != frame)
          old.emplace_back(tile.used, id);
      });
    std::ranges::sort(old, {}, &std::pair<std::uint64_t, tile_id_t>::first);
    for (const auto &[used, id] : old)
    {
      if (tile_bytes <= config.gpu_bytes)
        return;
      release(*tiles.find(id));
      tiles.erase(id);
    }
  }

  // How a tile's units become pixels. All that is large is taken care of here, in doubles: what a
  // shader is given is where the tile is on the picture, so a street is as steady at zoom 20 as a
  // continent is at 2.
  static gpu::constants_t place(const view_t &view, const stand_in_t &tile)
  {
    gpu::constants_t out;
    const double size = std::exp2(-tile.tile.z);
    const double unit = size * view.world_pixels() / tile_units;
    const double c = std::cos(view.bearing) * unit;
    const double s = std::sin(view.bearing) * unit;
    out.matrix[0] = float(c);
    out.matrix[1] = float(s);
    out.matrix[2] = float(-s);
    out.matrix[3] = float(c);
    const auto corner = view.to_pixel({tile.tile.x * size + tile.wrap, tile.tile.y * size});
    out.offset[0] = float(corner.x);
    out.offset[1] = float(corner.y);
    if (tile.area != tile.tile)
    {
      const int levels = tile.area.z - tile.tile.z;
      const float side = float(tile_units) / float(1 << levels);
      out.clip[0] = float(tile.area.x - (tile.tile.x << levels)) * side;
      out.clip[1] = float(tile.area.y - (tile.tile.y << levels)) * side;
      out.clip[2] = out.clip[0] + side;
      out.clip[3] = out.clip[1] + side;
    }
    return out;
  }

  std::expected<frame_t, std::string> render(gpu::target_t target, const view_t &view)
  {
    if (shown && arrived.empty() && shown->target.id == target.id && shown->view == view)
    {
      shown->frame.times = {};
      shown->frame.failed = failed;
      return shown->frame;
    }
    shown.reset();
    ++frame;
    frame_t out;
    auto last = std::chrono::steady_clock::now();
    const auto lap = [&](double &into)
    {
      const auto now = std::chrono::steady_clock::now();
      into += std::chrono::duration<double>(now - last).count();
      last = now;
    };
    // From straight above and with no heights the map is one picture; else it is some, on the ground.
    const bool heights = relief && config.relief != relief_look_t::none && relief->shows_at(view.zoom);
    const bool scene = view.pitch != 0 || heights;
    const auto known = heights_in(view, heights);
    wanted = scene ? cover_ground(view, std::clamp(int(std::floor(view.zoom)), 0, source.zoom_most()), known) : cover(view, source.zoom_most());
    lap(out.times.tiles);
    if (auto sent = upload_arrived(); !sent)
      return std::unexpected(sent.error());
    lap(out.times.upload);
    load_more();

    const auto places = stand_ins(tiles, wanted);
    std::vector<label_tile_t> named;
    lap(out.times.tiles);
    out.wanted = wanted.size();
    for (const auto &[id, wrap] : wanted)
      out.missing += tiles.find(id) ? 0 : 1;
    for (const auto &place_of : places)
    {
      auto *tile = tiles.find(place_of.tile);
      tile->used = frame;
      named.push_back({tile->labels, place_of});
    }

    std::vector<gpu::draw_t> draws;
    std::vector<gpu::scene_draw_t> parts;
    if (scene)
    {
      if (auto made = draw_scene(view, places, heights, out, parts); !made)
        return std::unexpected(made.error());
    }
    else
    {
      draw_flat(view, places, draws);
    }
    lap(out.times.draws);
    std::function<double(world_t)> height;
    if (heights)
      height = [this](world_t world) { return relief->height(world); };
    auto labels = place_labels(view, *style, named, *text, pinned, height);
    pinned = std::move(labels.pinned);
    if (!labels.plates.empty())
    {
      std::vector<gpu::line_segment_t> segments;
      for (const auto &plate : labels.plates)
        segments.push_back(plate.line);
      auto buffer = device.create_transient(gpu::buffer_kind_t::vertex, gpu::bytes_of(segments));
      if (!buffer)
        return std::unexpected(buffer.error());
      // Those that look the same follow each other, and are one draw.
      for (std::size_t i = 0; i < segments.size(); ++i)
      {
        const auto &plate = labels.plates[i];
        if (i > 0 && plate.color == labels.plates[i - 1].color && plate.width == labels.plates[i - 1].width)
        {
          ++draws.back().count;
          continue;
        }
        auto &draw = draws.emplace_back();
        draw.type = gpu::draw_type_t::line;
        draw.vertices = *buffer;
        draw.first = std::uint32_t(i);
        draw.count = 1;
        draw.constants.matrix[0] = draw.constants.matrix[3] = 1.0f / plate_t::units;
        std::ranges::copy(plate.color, draw.constants.color);
        draw.constants.width = plate.width;
      }
    }
    if (!labels.glyphs.empty())
    {
      if (auto sent = text->upload(device, glyphs); !sent)
        return std::unexpected(sent.error());
      auto buffer = device.create_transient(gpu::buffer_kind_t::vertex, gpu::bytes_of(labels.glyphs));
      if (!buffer)
        return std::unexpected(buffer.error());
      auto &draw = draws.emplace_back();
      draw.type = gpu::draw_type_t::glyph;
      draw.vertices = *buffer;
      draw.count = std::uint32_t(labels.glyphs.size());
      draw.texture = glyphs;
      draw.constants.spread = float(text_engine_t::spread_texels);
      draw.constants.atlas[0] = float(text_engine_t::atlas_extent.width);
      draw.constants.atlas[1] = float(text_engine_t::atlas_extent.height);
    }
    lap(out.times.labels);
    if (auto done = device.render(target, style->background, parts, draws); !done)
      return std::unexpected(done.error());
    lap(out.times.render);
    trim();
    bool settled = true;
    if (relief)
    {
      settled = relief->trim(frame);
      out.relief_bytes = relief->bytes();
    }

    out.tiles = places.size();
    out.draws += draws.size();
    out.scene_draws = parts.size();
    out.labels = labels.labels;
    out.kept = tiles.size();
    out.gpu_bytes = tile_bytes;
    out.failed = failed;
    out.built = tiles_made;
    if (settled)
      shown = {target, view, out};
    else
      ask_again();
    return out;
  }

  // The map with no names on it, from straight above.
  void draw_flat(const view_t &view, std::span<const stand_in_t> places, std::vector<gpu::draw_t> &draws)
  {
    struct drawn_t
    {
      const tile_t *tile;
      gpu::constants_t constants;
    };
    std::vector<drawn_t> drawn;
    for (const auto &place_of : places)
      drawn.push_back({tiles.find(place_of.tile), place(view, place_of)});
    // By layer and then by tile: a road's edge is never on top of the road it meets next door.
    for (const auto &layer : style->layers)
    {
      if (view.zoom < layer.zoom_from || view.zoom >= layer.zoom_to)
        continue;
      const bool line = style->shapes[layer.shape].kind == shape_kind_t::line;
      const float width = line ? (layer.width.at(view.zoom) + 2 * layer.edge) * float(view.scale) : 0;
      const float opacity = layer.fade > 0 ? float(std::clamp((view.zoom - layer.zoom_from) / layer.fade, 0.0, 1.0)) : 1.0f;
      const float shift = layer.shift.at(view.zoom) * float(view.scale);
      for (const auto &[tile, constants] : drawn)
      {
        const auto &range = tile->shapes[layer.shape];
        if (range.count == 0)
          continue;
        auto &draw = draws.emplace_back(gpu::draw_t{.type = line ? gpu::draw_type_t::line : gpu::draw_type_t::fill,
                                                    .vertices = line ? tile->segments : tile->vertices,
                                                    .indices = line ? gpu::buffer_t{} : tile->indices,
                                                    .first = range.first,
                                                    .count = range.count,
                                                    .texture = {},
                                                    .constants = constants});
        std::ranges::copy(layer.color, draw.constants.color);
        draw.constants.color[3] *= opacity;
        draw.constants.soft = layer.soft * float(view.scale);
        draw.constants.form = float(layer.form);
        draw.constants.offset[0] += shift;
        draw.constants.offset[1] += shift;
        draw.constants.width = width;
        draw.constants.dash = layer.dash * float(view.scale);
        draw.constants.gap = layer.gap * float(view.scale);
      }
    }
  }

  // A picture to lay on the ground, at least so large. One that is there is used again while it is not
  // far too large: the view changes a little with every frame, and a target is not made in no time.
  std::expected<void, std::string> make_canvas(std::size_t i, gpu::extent_t &size)
  {
    if (i >= canvases.size())
      canvases.resize(i + 1);
    auto &canvas = canvases[i];
    if (canvas.size.width >= size.width && canvas.size.height >= size.height && std::int64_t(canvas.size.width) * canvas.size.height <= 2 * std::int64_t(size.width) * size.height)
    {
      size = canvas.size;
      return {};
    }
    device.destroy(canvas.target);
    canvas = {};
    auto made = device.create_target(size);
    if (!made)
      return std::unexpected(made.error());
    canvas = {*made, size};
    return {};
  }

  std::expected<void, std::string> make_ground()
  {
    if (level_vertices)
      return {};
    constexpr auto side = std::int16_t(tile_units);
    constexpr std::array<std::uint8_t, 4> up{128, 128, 255, 255};
    const std::vector<gpu::solid_vertex_t> corners{{0, 0, 0, up}, {side, 0, 0, up}, {0, side, 0, up}, {side, side, 0, up}};
    const std::vector<std::uint32_t> square{0, 1, 2, 2, 1, 3};
    const auto triangles = relief_indices();
    relief_index_count = std::uint32_t(triangles.size());
    for (const auto &[into, kind, bytes] : {std::tuple{&level_indices, gpu::buffer_kind_t::index, gpu::bytes_of(square)}, std::tuple{&relief_triangles, gpu::buffer_kind_t::index, gpu::bytes_of(triangles)},
                                            std::tuple{&level_vertices, gpu::buffer_kind_t::vertex, gpu::bytes_of(corners)}})
    {
      auto made = device.create_buffer(kind, bytes);
      if (!made)
        return std::unexpected(made.error());
      *into = *made;
    }
    return {};
  }

  // With the middle of the view, whatever else is known: where only mountains have come, higher than the
  // camera is while it waits for the valley it is over, there would be nothing to see, or to load.
  height_range_t heights_in(const view_t &view, bool heights) const
  {
    if (!heights)
      return {};
    const auto &known = relief->heights();
    return {std::min(known.low, view.ground), std::max(known.high, view.ground)};
  }

  // The map drawn flat into pictures, and the parts of a scene that show them on the ground, with what
  // stands on it.
  std::expected<void, std::string> draw_scene(const view_t &view, const std::vector<stand_in_t> &places, bool heights, frame_t &out, std::vector<gpu::scene_draw_t> &parts)
  {
    if (auto made = make_ground(); !made)
      return made;

    // The ground, by tiles of its own.
    struct piece_t
    {
      placed_tile_t tile;
      gpu::buffer_t vertices;
      height_range_t heights;
      bool level = true;
      std::array<float, 16> clip{};
      tile_sight_t sight;
    };
    std::vector<piece_t> pieces;
    const auto known = heights_in(view, heights);
    const auto ground = cover_ground(view, std::clamp(int(std::floor(view.zoom)), 0, relief_store_t::zoom_most), known);
    if (heights)
      out.missing_relief = relief->want(frame, ground, source.zoom_most(), [this](tile_id_t id) { return failures.contains(id); });
    std::vector<std::vector<gpu::solid_vertex_t>> guessed;
    std::vector<std::pair<std::size_t, std::size_t>> guess_of;
    height_range_t seen{1e300, -1e300};
    for (const auto &tile : ground)
    {
      piece_t piece{.tile = tile, .vertices = level_vertices};
      tile_id_t found_at;
      if (auto *own = heights && relief->reaches(tile.id) ? relief->ground_round(tile.id, found_at) : nullptr)
      {
        own->used = frame;
        piece.level = false;
        piece.heights = {own->shape->low, own->shape->high};
        piece.vertices = own->vertices;
        if (found_at != tile.id)
        {
          guess_of.emplace_back(pieces.size(), guessed.size());
          guessed.push_back(part_of(*own->shape, found_at, tile.id));
        }
      }
      piece.sight = sight_of(view, tile, piece.heights);
      if (!piece.sight.seen)
      {
        if (!guess_of.empty() && guess_of.back().first == pieces.size())
        {
          guess_of.pop_back();
          guessed.pop_back();
        }
        continue;
      }
      seen = {std::min(seen.low, piece.heights.low), std::max(seen.high, piece.heights.high)};
      piece.clip = clip_matrix(view, tile);
      pieces.push_back(piece);
    }
    if (pieces.empty())
      return {};

    auto pictures = ground_pictures(view, seen);
    out.pictures = pictures.size();
    for (std::size_t i = 0; i < pictures.size(); ++i)
    {
      auto &flat = pictures[i].view;
      if (auto made = make_canvas(i, flat.size); !made)
        return made;
      std::vector<stand_in_t> inside;
      for (const auto &place_of : places)
      {
        if (sight_of(flat, {place_of.area, place_of.wrap}, {}).seen)
          inside.push_back(place_of);
      }
      std::vector<gpu::draw_t> draws;
      draw_flat(flat, inside, draws);
      out.draws += draws.size();
      if (auto done = device.render(canvases[i].target, style->background, draws); !done)
        return done;
    }

    // Transients last until the next render(), so after those.
    for (const auto &[piece, guess] : guess_of)
    {
      auto made = device.create_transient(gpu::buffer_kind_t::vertex, gpu::bytes_of(guessed[guess]));
      if (!made)
        return std::unexpected(made.error());
      pieces[piece].vertices = *made;
    }
    // The furthest picture first, and each nearer one over it.
    for (std::size_t i = pictures.size(); i-- > 0;)
    {
      const auto &picture = pictures[i];
      for (const auto &piece : pieces)
      {
        if (piece.sight.to < picture.from || piece.sight.from > picture.to)
          continue;
        auto &part = parts.emplace_back();
        part.type = gpu::scene_type_t::ground;
        part.vertices = piece.vertices;
        part.indices = piece.level ? level_indices : relief_triangles;
        part.count = piece.level ? 6 : relief_index_count;
        part.picture = canvases[i].target;
        std::ranges::copy(piece.clip, part.constants.clip);
        const auto at = place(picture.view, {piece.tile.id, piece.tile.id, piece.tile.wrap});
        const float width = float(picture.view.size.width);
        const float height = float(picture.view.size.height);
        auto &own = part.constants.own;
        own[0] = at.matrix[0] / width;
        own[1] = at.matrix[1] / height;
        own[2] = at.matrix[2] / width;
        own[3] = at.matrix[3] / height;
        own[4] = at.offset[0] / width;
        own[5] = at.offset[1] / height;
        own[6] = i + 1 < pictures.size() ? float(picture.to) : 0.0f;
        own[7] = heights ? 1.0f : 0.0f;
      }
    }
    if (heights && config.relief != relief_look_t::ground)
      draw_standing(view, out, parts);
    return {};
  }

  // The part of a coarser tile's ground that is another tile, as that tile's own would be.
  static std::vector<gpu::solid_vertex_t> part_of(const relief_t &from, tile_id_t round, tile_id_t tile)
  {
    const int levels = tile.z - round.z;
    const double part = std::exp2(-levels);
    const double left = (tile.x - (round.x << levels)) * part * tile_units;
    const double top = (tile.y - (round.y << levels)) * part * tile_units;
    return relief_vertices(tile, [&](double x, double y) { return from.at(left + x * part, top + y * part); });
  }

  // Buildings and points.
  void draw_standing(const view_t &view, frame_t &out, std::vector<gpu::scene_draw_t> &parts)
  {
    const int depth = source.zoom_most();
    if (int(std::floor(view.zoom)) < depth)
      return;
    const auto &colors = style->relief;
    const auto known = heights_in(view, true);
    std::vector<placed_tile_t> pointed;
    const auto see = cover_ground(view, std::min(int(std::floor(view.zoom)), relief_store_t::zoom_most), known);
    for (const auto &tile : see)
    {
      tile_id_t found_at;
      if (!relief->reaches(tile.id) || !relief->ground_round(tile.id, found_at) || found_at.z < depth)
        continue;
      const placed_tile_t found{found_at, tile.wrap};
      if (std::ranges::find(pointed, found) == pointed.end())
        pointed.push_back(found);
    }

    const bool solid = config.relief == relief_look_t::solid;
    for (const auto &tile : cover_ground(view, depth, known))
    {
      if (!solid || !relief->surveyed(tile.id))
        continue;
      auto *site = relief->site(tile.id);
      out.missing_relief += site && site->ready ? 0 : failures.contains(tile.id) ? 0 : 1;
      if (!site || site->count == 0)
        continue;
      site->used = frame;
      if (!sight_of(view, tile, site->heights).seen)
        continue;
      auto &part = parts.emplace_back();
      part.type = gpu::scene_type_t::solid;
      part.vertices = site->vertices;
      part.indices = site->indices;
      part.count = site->count;
      std::ranges::copy(clip_matrix(view, tile), part.constants.clip);
      std::ranges::copy(colors.building, part.constants.own);
    }

    for (const auto &tile : pointed)
    {
      const auto &points = *relief->ground(tile.id);
      std::uint32_t first = 0;
      const auto clip = clip_matrix(view, tile);
      for (const auto &[count, color] : {std::pair{points.plants, colors.plant}, std::pair{points.others, colors.other}, std::pair{solid ? 0u : points.buildings, colors.building}})
      {
        const auto from = std::exchange(first, first + count);
        if (count == 0)
          continue;
        auto &part = parts.emplace_back();
        part.type = gpu::scene_type_t::point;
        part.vertices = points.points;
        part.first = from;
        part.count = count;
        std::ranges::copy(clip, part.constants.clip);
        auto &own = part.constants.own;
        own[0] = float(view.size.width);
        own[1] = float(view.size.height);
        // As large as makes a surface of them, seen from where it is thinnest.
        own[2] = float(points.shape->spacing * view.metre_pixels() * 1.3);
        own[3] = float(1.5 * view.scale);
        std::ranges::copy(color, own + 4);
      }
    }
  }

  void forget_tiles()
  {
    ++epoch;
    shown.reset();
    tiles.each([&](tile_id_t, tile_t &tile) { release(tile); });
    tiles = {};
    arrived.clear();
    busy.clear();
    failures.clear();
  }
};

map_t::map_t() = default;

map_t::~map_t()
{
  _impl->forget_tiles();
  _impl->device.destroy(_impl->glyphs);
  for (const auto &canvas : _impl->canvases)
    _impl->device.destroy(canvas.target);
  for (const auto buffer : {_impl->level_vertices, _impl->level_indices, _impl->relief_triangles})
    _impl->device.destroy(buffer);
}

std::expected<std::unique_ptr<map_t>, std::string> map_t::create(vio::event_loop_t &loop, gpu::device_t &device, tile_source_t &source, map_config_t config)
{
  auto text = text_engine_t::create();
  if (!text)
    return std::unexpected(text.error());
  auto glyphs = device.create_texture(text_engine_t::atlas_extent);
  if (!glyphs)
    return std::unexpected(glyphs.error());
  std::unique_ptr<map_t> map(new map_t());
  map->_impl = std::make_unique<impl_t>(loop, device, source, std::move(config));
  map->_impl->text = std::move(*text);
  map->_impl->glyphs = *glyphs;
  if (auto &impl = *map->_impl; impl.config.survey || impl.config.terrain)
  {
    impl.relief = std::make_unique<relief_store_t>(loop, device, impl.config.survey, impl.config.terrain, impl.pool, impl.jobs, impl.cancel,
                                                   [&impl]
                                                   {
                                                     impl.shown.reset();
                                                     if (impl.changed)
                                                       impl.changed();
                                                   });
  }
  return map;
}

std::expected<frame_t, std::string> map_t::render(gpu::target_t target, const view_t &view)
{
  return _impl->render(target, view);
}

const std::string &map_t::last_failure() const noexcept
{
  return _impl->failure.empty() && _impl->relief ? _impl->relief->failure() : _impl->failure;
}

void map_t::on_change(std::function<void()> changed)
{
  _impl->changed = std::move(changed);
}

void map_t::set_style(style_t style)
{
  const bool keep = same_tiles(*_impl->style, style);
  _impl->shown.reset();
  _impl->style = std::make_shared<const style_t>(std::move(style));
  if (!keep)
    _impl->forget_tiles();
}

void map_t::set_relief(relief_look_t look)
{
  _impl->shown.reset();
  _impl->config.relief = look;
}

double map_t::height(world_t world) const
{
  return _impl->relief && _impl->config.relief != relief_look_t::none ? _impl->relief->height(world) : 0;
}

vio::task_t<void> map_t::close()
{
  _impl->closing = true;
  _impl->changed = nullptr;
  if (_impl->relief)
    _impl->relief->stop();
  _impl->cancel.cancel();
  co_await _impl->jobs.all_done();
}
} // namespace tessera
