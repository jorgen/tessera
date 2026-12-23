// A map in a window. vui gives the window, the controls and the input; tessera makes the
// device, lends it to vui, and draws the map into a picture that vui shows as a texture.
//
//   tessera_viewer [<lat> <lon> <zoom> [milliseconds [pitch in degrees]]]
//
// Drag to move, wheel to zoom, drag with the right button to turn, and up and down to lean back. The
// button that names the look goes on to the next one, and so does the one that names what is shown of
// the heights (heights.h). With a number of milliseconds it closes by itself. In a browser what is shown is
// in the page's address instead, two fingers move, zoom and turn, and viewer_page.h is what it has to
// do with the page. In the environment: TESSERA_TILES is another place to get tiles from, a URL with
// {z}, {x} and {y} in it, TESSERA_APPLICATION what the program calls itself to that server, and
// TESSERA_API what to draw with: vulkan, gl, d3d11, d3d12 or metal.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <numbers>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <vio/operation/sleep.h>
#include <vio/run.h>
#include <vui/ui/ui.h>
#include <vui/ui/widgets.h>
#include <vui/vui.h>

#include <tessera/gpu/api.h>
#include <tessera/map.h>

#include "heights.h"
#include "viewer_gpu.h"
#if defined(__EMSCRIPTEN__)
#include "viewer_page.h"
#endif

using namespace std::chrono_literals;

namespace
{
// Draws the map when the view asks for it, into a target as large as its box.
class painter_t
{
public:
  painter_t(const viewer_gpu_t &gpu, tessera::map_t &map)
    : _gpu(gpu)
    , _device(*gpu.device)
    , _map(map)
  {
  }

  ~painter_t()
  {
    _device.destroy(_target);
  }
  painter_t(const painter_t &) = delete;
  painter_t &operator=(const painter_t &) = delete;

  void draw(const tessera::view_t &view)
  {
    if (view.size.width <= 0 || view.size.height <= 0)
      return;
    if (view.size != _size)
    {
      _device.destroy(_target);
      _target = {};
      _size = {};
      auto made = _device.create_target(view.size);
      if (!made)
      {
        error = made.error();
        return;
      }
      _target = *made;
      _size = view.size;
      picture = _gpu.picture(_target);
    }
    if (auto drawn = _map.render(_target, view))
    {
      frame = *drawn;
      ++frames;
      error.clear();
    }
    else
    {
      error = drawn.error();
    }
  }

  [[nodiscard]] tessera::map_t &map() const noexcept
  {
    return _map;
  }

  vui::native_texture_t picture;
  tessera::frame_t frame;
  std::size_t frames = 0;
  std::string error;

private:
  const viewer_gpu_t &_gpu;
  tessera::gpu::device_t &_device;
  tessera::map_t &_map;
  tessera::gpu::target_t _target;
  tessera::gpu::extent_t _size;
};

constexpr vui::color_t clear{0, 0, 0, 0};

// What lies on the map is in the map's own colours: paper on a light one, slate on a dark one.
struct plate_colors_t
{
  vui::color_t plate, hovered, edge, ink;
};

plate_colors_t plate_colors(bool dark)
{
  if (dark)
    return {{0.15f, 0.17f, 0.20f, 1}, {0.22f, 0.25f, 0.29f, 1}, {0.32f, 0.36f, 0.42f, 1}, {0.85f, 0.88f, 0.91f, 1}};
  return {{0.99f, 0.98f, 0.96f, 1}, {1, 1, 1, 1}, {0.80f, 0.77f, 0.72f, 1}, {0.17f, 0.21f, 0.26f, 1}};
}

// A button on the map.
struct knob_t
{
  struct props_t
  {
    std::string label;
    float size = 13;
    bool dark = false;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  vui::input_source_t press{vui::focusable};

  [[nodiscard]] vui::node_t view() const
  {
    const auto colors = plate_colors(props.dark);
    return vui::box_t{.size = {34, 34},
                      .color = press.hovered() ? colors.hovered : colors.plate,
                      .radius = 8,
                      .border_width = press.focus_visible() ? 2.0f : 1.0f,
                      .border_color = press.focus_visible() ? colors.ink : colors.edge,
                      .shadow = {.x = 0, .y = 1, .blur = 4, .color = {0, 0, 0, 0.18f}},
                      .events = press,
                      .padding = {10, 0},
                      .children = {vui::text_t{.text = props.label, .size = props.size, .color = colors.ink, .tight = true}}};
  }
};

struct viewer_t
{
  painter_t *painter = nullptr;
  tessera::view_t camera;
  // Which of tessera::styles().
  std::size_t look = 0;
  // Whether there are heights, what of them is shown, and whose they are. Only a scan has buildings, so
  // without one the first of `reliefs` to choose is Hills.
  bool heights = false;
  std::size_t relief_first = 0;
  std::size_t relief = 0;
  std::string credit = "\u00a9 OpenStreetMap contributors";

  vui::input_source_t area;
  knob_t closer, further, north, tilt, theme, stand;

  struct relief_name_t
  {
    tessera::relief_look_t look;
    const char *name;
  };
  static constexpr relief_name_t reliefs[] = {{tessera::relief_look_t::solid, "Buildings"}, {tessera::relief_look_t::points, "Points"}, {tessera::relief_look_t::ground, "Hills"}, {tessera::relief_look_t::none, "Level"}};

  vui::scope_t *scope = nullptr;
  // Where a zoom is going, and the pixel it leaves in place.
  double zoom_to = 0;
  tessera::pixel_t anchor;
  bool gliding = false;
  // Where the camera is leaning to.
  double pitch_to = 0;
  bool leaning = false;

  // The view runs once for a frame however many events came before it, and before the toolkit draws.
  // So this is where the map is drawn: once for a frame that shows it, and never otherwise.
  vui::node_t view() const
  {
    const auto room = area.laid_out();
    painter->draw(seen());
#if defined(__EMSCRIPTEN__)
    page::show(camera);
#endif
    const auto &frame = painter->frame;
    const auto place = tessera::to_lat_lon(camera.center);
    std::string status = std::format("{:.4f}, {:.4f}  zoom {:.1f}", place.lat, place.lon, camera.zoom);
    if (frame.missing + frame.missing_relief > 0)
      status += std::format("  loading {}", frame.missing + frame.missing_relief);
    if (!painter->error.empty())
      status = painter->error;
    const auto look_name = tessera::styles()[look].name;
    const bool dark = look_name.ends_with("dark");
    const auto note = [colors = plate_colors(dark)](std::string text)
    { return vui::box_t{.color = colors.plate, .radius = 6, .padding = {8, 3}, .children = {vui::text_t{.text = std::move(text), .size = 12, .color = colors.ink}}}; };
    const vui::extent_t all{room.width, room.height};
    std::vector<vui::node_t> knobs;
    knobs.push_back(vui::mount(closer, {.label = "+", .size = 18, .dark = dark}));
    knobs.push_back(vui::mount(further, {.label = "\u2212", .size = 18, .dark = dark}));
    knobs.push_back(vui::mount(north, {.label = "N", .dark = dark}));
    knobs.push_back(vui::mount(tilt, {.label = camera.pitch > 0 ? "2D" : "3D", .dark = dark}));
    knobs.push_back(vui::mount(theme, {.label = title_of(look_name), .dark = dark}));
    if (heights)
      knobs.push_back(vui::mount(stand, {.label = reliefs[relief].name, .dark = dark}));
    // A box that clips has the size it is given, not that of the picture that follows it.
    return vui::box_t{.size = {1, 1},
                      .color = clear,
                      .events = area,
                      .grow = 1,
                      .align_x = vui::align_t::start,
                      .align_y = vui::align_t::start,
                      .clip = true,
                      .children = {
                        vui::texture_t{.size = all, .texture = painter->picture},
                        vui::at_t{.x = 12, .y = 12, .children = {vui::column_t{.gap = 6, .children = std::move(knobs)}}},
                        vui::box_t{.size = all, .color = clear, .padding = {8, 8}, .align_x = vui::align_t::start, .align_y = vui::align_t::end, .children = {note(std::move(status))}},
#if !defined(__EMSCRIPTEN__)
                        // The licence of the data asks for this to be shown. The page shows its own, with a link.
                        vui::box_t{.size = all, .color = clear, .padding = {8, 8}, .align_x = vui::align_t::end, .align_y = vui::align_t::end, .children = {note(credit)}},
#endif
                      }};
  }

  // "fjord-light" as "Fjord light".
  static std::string title_of(std::string_view name)
  {
    std::string out(name);
    std::ranges::replace(out, '-', ' ');
    out.front() = char(std::toupper(static_cast<unsigned char>(out.front())));
    return out;
  }

  // The camera as it is drawn: in the pixels of the box.
  [[nodiscard]] tessera::view_t seen() const
  {
    auto out = camera;
    const auto room = area.laid_out();
    out.scale = scope ? scope->scale() : 1;
    out.size = {int(std::lround(room.width * out.scale)), int(std::lround(room.height * out.scale))};
    if (out.size.width > 0 && out.size.height > 0)
      out.normalize();
    return out;
  }

  [[nodiscard]] tessera::pixel_t pixel_of(vui::point_t position) const
  {
    const auto room = area.laid_out();
    const double scale = scope ? scope->scale() : 1;
    return {(position.x - room.x) * scale, (position.y - room.y) * scale};
  }

  void zoom_by(vui::scope_t &in, double levels, tessera::pixel_t at)
  {
    camera = seen();
    zoom_to = std::clamp((gliding ? zoom_to : camera.zoom) + levels, 0.0, tessera::view_t::zoom_most);
    anchor = at;
    if (!gliding)
      in.spawn(glide(in));
  }

#if defined(__EMSCRIPTEN__)
  void pinch(const page::pinch_t &by)
  {
    camera = seen();
    const double scale = camera.scale;
    const tessera::pixel_t at{by.x * scale, by.y * scale};
    camera.pan(by.dx * scale, by.dy * scale);
    camera.zoom_about(at, std::clamp(camera.zoom + std::log2(by.factor), 0.0, tessera::view_t::zoom_most));
    camera.turn_about(at, camera.bearing + by.turn);
    zoom_to = camera.zoom; // where a glide that is on its way ends
  }
#endif

  vui::behaviour_t lean(vui::scope_t &in)
  {
    leaning = true;
    auto before = std::chrono::steady_clock::now();
    while (co_await vio::sleep(in.loop(), 8ms, in.token()))
    {
      const auto now = std::chrono::steady_clock::now();
      const double part = 1 - std::exp(-std::chrono::duration<double>(now - before).count() / 0.1);
      before = now;
      const double left = pitch_to - camera.pitch;
      camera.pitch = std::abs(left) < 0.002 ? pitch_to : camera.pitch + left * part;
      if (camera.pitch == pitch_to)
        break;
    }
    leaning = false;
  }

  // The camera goes round a place on the ground, and follows that over the hills: not at once, or
  // every wall and bump would be felt.
  vui::behaviour_t follow(vui::scope_t &in)
  {
    while (co_await vio::sleep(in.loop(), 16ms, in.token()))
    {
      const double left = painter->map().height(camera.center) - camera.ground;
      if (std::abs(left) < 0.05)
        continue;
      camera.ground += std::abs(left) < 0.1 ? left : left * 0.12;
      in.invalidate();
    }
  }

  vui::behaviour_t glide(vui::scope_t &in)
  {
    gliding = true;
    auto before = std::chrono::steady_clock::now();
    while (co_await vio::sleep(in.loop(), 8ms, in.token()))
    {
      const auto now = std::chrono::steady_clock::now();
      const double part = 1 - std::exp(-std::chrono::duration<double>(now - before).count() / 0.07);
      before = now;
      camera = seen();
      const double left = zoom_to - camera.zoom;
      const double was = camera.zoom;
      camera.zoom_about(anchor, std::abs(left) < 0.003 ? zoom_to : camera.zoom + left * part);
      // There, or as far out as the world goes.
      if (camera.zoom == was || camera.zoom == zoom_to)
        break;
    }
    gliding = false;
  }

  // The map says when a tile has come, for as long as this is shown.
  struct listening_t
  {
    painter_t &painter;
    ~listening_t()
    {
      painter.map().on_change(nullptr);
    }
  };

  vui::behaviour_t behave(vui::scope_t &in)
  {
    scope = &in;
    const listening_t listening{*painter};
    painter->map().on_change([&in] { in.invalidate(); });
#if defined(__EMSCRIPTEN__)
    const page::listener_t page(
      in.loop(),
      [this, &in](const page::pinch_t &by)
      {
        pinch(by);
        in.invalidate();
      },
      [this, &in]
      {
        camera = page::place(camera).value_or(camera);
        zoom_to = camera.zoom;
        in.invalidate();
      });
#endif

    if (heights)
      in.spawn(follow(in));

    auto drags = vui::subscribe<vui::drag_event_t>(area);
    auto wheels = vui::subscribe<vui::wheel_event_t>(area);
    auto buttons = vui::subscribe<vui::mouse_event_t>(area);
    auto presses = vui::subscribe<vui::press_event_t>(closer.press, further.press, north.press, tilt.press, theme.press, stand.press);
    auto events = vui::merge(in, drags, wheels, buttons, presses);
    tessera::pixel_t held;
    std::optional<tessera::pixel_t> turning;
    while (auto event = co_await events)
    {
      const auto middle = [&] { return tessera::pixel_t{seen().size.width * 0.5, seen().size.height * 0.5}; };
      if (const auto *drag = std::get_if<vui::drag_event_t>(&*event))
      {
        const auto at = pixel_of(drag->position);
        if (drag->phase == vui::drag_phase_t::begin && drag->clicks == 2)
          zoom_by(in, 1, at);
        else if (drag->phase == vui::drag_phase_t::move)
        {
          camera = seen();
          camera.pan(at.x - held.x, at.y - held.y);
        }
        held = at;
      }
      else if (const auto *wheel = std::get_if<vui::wheel_event_t>(&*event))
      {
        double levels = wheel->dy * 0.35;
#if defined(__EMSCRIPTEN__)
        // Two fingers on a touchpad come as a wheel with Ctrl held, a hundredth of a notch for each
        // part in a hundred they are further apart.
        if (vui::has(wheel->modifiers, vui::modifier_t::control))
          levels = wheel->dy * std::numbers::log2e;
#endif
        zoom_by(in, levels, pixel_of(wheel->position));
      }
      else if (const auto *mouse = std::get_if<vui::mouse_event_t>(&*event))
      {
        const auto at = pixel_of(mouse->position);
        if (mouse->button != vui::pointer_button_t::right)
          continue;
        if (mouse->phase == vui::mouse_phase_t::press)
          turning = at;
        else if (mouse->phase == vui::mouse_phase_t::release)
          turning.reset();
        else if (turning)
        {
          camera = seen();
          camera.turn_about(middle(), camera.bearing + (at.x - turning->x) * 0.005 / camera.scale);
          if (!leaning)
            camera.pitch = std::clamp(camera.pitch - (at.y - turning->y) * 0.005 / camera.scale, 0.0, tessera::view_t::pitch_most);
          turning = at;
        }
      }
      else if (const auto *press = std::get_if<vui::press_event_t>(&*event))
      {
        if (press->source == &closer.press)
          zoom_by(in, 1, middle());
        else if (press->source == &further.press)
          zoom_by(in, -1, middle());
        else if (press->source == &north.press)
        {
          camera = seen();
          camera.turn_about(middle(), 0);
        }
        else if (press->source == &tilt.press)
        {
          pitch_to = camera.pitch > 0 ? 0.0 : 0.96;
          if (!leaning)
            in.spawn(lean(in));
        }
        else if (press->source == &stand.press)
        {
          relief = relief + 1 < std::size(reliefs) ? relief + 1 : relief_first;
          painter->map().set_relief(reliefs[relief].look);
        }
        else
        {
          look = (look + 1) % tessera::styles().size();
          painter->map().set_style(tessera::styles()[look].make());
        }
      }
    }
  }
};

vio::task_t<void> close_when_asked(vio::event_loop_t &loop, vui::window_t &window, std::chrono::milliseconds limit)
{
  auto requests = window.subscribe<vui::close_request_t>();
  if (limit.count() > 0)
    (void)co_await vio::sleep(loop, limit);
  else
    (void)co_await requests;
  window.close();
}

struct options_t
{
  tessera::view_t camera;
  std::chrono::milliseconds limit{0};
};

vio::task_t<int> run(vio::event_loop_t &loop, const options_t &options)
{
  auto display = vui::display_t::open(loop);
  if (!display)
  {
    std::println(stderr, "no display: {}", display.error().msg);
    co_return 1;
  }
  auto window = vui::window_t::create(*display, {.title = "tessera", .size = {1100, 750}});
  if (!window)
  {
    std::println(stderr, "no window: {}", window.error().msg);
    co_return 1;
  }
  auto gpu = co_await make_viewer_gpu(loop, *display, *window, tessera::gpu::api_from_environment());
  if (!gpu)
  {
    std::println(stderr, "{}", gpu.error());
#if defined(__EMSCRIPTEN__)
    page::failed(gpu.error());
#endif
    co_return 1;
  }
  std::println("{}", gpu->device->name());
  tessera::http_source_config_t from;
  if (const char *url = std::getenv("TESSERA_TILES"))
    from.url = url;
  if (const char *name = std::getenv("TESSERA_APPLICATION"))
    from.application = name;
  const auto source = tessera::make_http_source(loop, from);
  const auto ground = co_await ground_from_environment(loop);
  auto *const terrain = ground.source();
  vio::thread_pool_t pool(2);
  const auto survey = co_await survey_from_environment(loop, pool);
  if (!survey)
    std::println(stderr, "no scan: {}", survey.error());
  tessera::map_config_t looks;
  looks.terrain = terrain;
  looks.survey = survey ? survey->get() : nullptr;
  auto map = tessera::map_t::create(loop, *gpu->device, *source, std::move(looks));
  if (!map)
  {
    std::println(stderr, "{}", map.error());
#if defined(__EMSCRIPTEN__)
    page::failed(map.error());
#endif
    co_return 1;
  }

  bool ours = false;
  tessera::frame_t last;
  std::size_t frames = 0;
  {
    auto closing = close_when_asked(loop, *window, options.limit);
    painter_t painter(*gpu, **map);
    viewer_t viewer;
    viewer.painter = &painter;
    viewer.camera = options.camera;
    const bool scanned = survey && *survey;
    viewer.heights = terrain || scanned;
    viewer.relief = viewer.relief_first = scanned ? 0 : 2;
    if (terrain)
      viewer.credit += ", heights: " + ground.credit();
    if (const char *whose = std::getenv("TESSERA_DEW_CREDIT"); whose && scanned)
      viewer.credit += std::format(", {}", whose);
    vui::run_config_t config;
    gpu->lend(config);
    config.on_renderer = [&ours, asked = tessera::gpu::name_of(gpu->api)](std::string_view what)
    {
      std::println("renderer: {}", what);
      ours = what.starts_with(asked);
#if defined(__EMSCRIPTEN__)
      if (!ours)
        page::lost();
#endif
    };
    co_await vui::run(*window, viewer, std::move(config));
    co_await std::move(closing);
    last = painter.frame;
    frames = painter.frames;
  }
  co_await (*map)->close();
  std::println("{} frames; the last had {} tiles, {} draws, {} labels, {} missing; {} loads failed", frames, last.tiles, last.draws, last.labels, last.missing, last.failed);
  if (const auto &why = (*map)->last_failure(); !why.empty())
    std::println(stderr, "the last to fail was {}", why);
  // Any other renderer would have shown an empty box.
  co_return ours &&last.tiles > 0 ? 0 : 1;
}
} // namespace

int main(int argc, char **argv)
{
  options_t options;
  options.camera.center = tessera::to_world({argc > 1 ? std::atof(argv[1]) : 59.9115, argc > 2 ? std::atof(argv[2]) : 10.7450});
  options.camera.zoom = argc > 3 ? std::atof(argv[3]) : 13.5;
  options.camera.pitch = argc > 5 ? std::atof(argv[5]) * std::numbers::pi / 180 : 0;
#if defined(__EMSCRIPTEN__)
  options.camera = page::place(options.camera).value_or(options.camera);
#endif
  options.limit = std::chrono::milliseconds(argc > 4 ? std::atoi(argv[4]) : 0);
  // A copy, since in a browser main() returns before any of it has run.
  return vio::run([options](vio::event_loop_t &loop) { return run(loop, options); });
}
