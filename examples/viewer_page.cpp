#include "viewer_page.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include <emscripten.h>

// clang-format off
EM_JS_DEPS(viewer_page, "$UTF8ToString");

// Zoom, latitude, longitude and both degrees at `out`, when the address has at least the first three.
EM_JS(int, page_place, (double *out), {
  const parts = location.hash.slice(1).split('/').map(Number);
  if (parts.length < 3 || location.hash.includes('//') || parts.some((part) => !Number.isFinite(part))) return 0;
  for (let i = 0; i < 5; ++i) HEAPF64[(out >> 3) + i] = parts[i] || 0;
  return 1;
});

// Browsers allow only so many changes of the address in a while.
EM_JS(void, page_show, (double zoom, double lat, double lon, double degrees, double leaning), {
  const page = Module.page ||= {};
  let place = '#' + zoom.toFixed(2) + '/' + lat.toFixed(5) + '/' + lon.toFixed(5);
  if (Math.abs(degrees) >= 0.05 || leaning >= 0.05) place += '/' + degrees.toFixed(1);
  if (leaning >= 0.05) place += '/' + leaning.toFixed(1);
  page.place = place;
  page.timer ||= setTimeout(() => {
    page.timer = 0;
    if (location.hash !== page.place) history.replaceState(null, "", page.place);
  }, 400);
});

EM_JS(void, page_listen, (), {
  const canvas = document.getElementById('canvas');
  const page = Module.page ||= {};
  const stop = page.stop = new AbortController();
  let before = null;
  let turned = 0;
  // A turn counts once it is meant: fingers that only part are never quite straight.
  const least = 0.15;
  const read = (touches) => {
    const box = canvas.getBoundingClientRect();
    const [a, b] = touches;
    const dx = b.clientX - a.clientX;
    const dy = b.clientY - a.clientY;
    return {x : (a.clientX + b.clientX) / 2 - box.left, y : (a.clientY + b.clientY) / 2 - box.top, apart : Math.max(Math.hypot(dx, dy), 1), angle : Math.atan2(dy, dx)};
  };
  const start = (event) => {
    before = event.touches.length === 2 ? read(event.touches) : null;
    turned = 0;
  };
  const options = {passive : true, signal : stop.signal};
  canvas.addEventListener('touchstart', start, options);
  canvas.addEventListener('touchend', start, options);
  canvas.addEventListener('touchcancel', start, options);
  canvas.addEventListener('touchmove', (event) => {
    if (!before || event.touches.length !== 2) return;
    const now = read(event.touches);
    let turn = now.angle - before.angle;
    turn -= Math.round(turn / (2 * Math.PI)) * 2 * Math.PI;
    if (Math.abs(turned) < least) {
      turned += turn;
      turn = 0;
    }
    _page_pinched(now.x, now.y, now.x - before.x, now.y - before.y, now.apart / before.apart, turn);
    before = now;
  }, options);
  addEventListener('hashchange', () => {
    // Not what page_show() was about to write over it.
    clearTimeout(page.timer);
    page.timer = 0;
    _page_moved();
  }, {signal : stop.signal});
});

EM_JS(void, page_unlisten, (), { Module.page.stop.abort(); });

EM_JS(void, page_failed, (const char *why), { Module.failed(UTF8ToString(why)); });

EM_JS(void, page_lost, (), {
  if (performance.now() > 10000) location.reload();
  else Module.failed('the graphics device was lost');
});
// clang-format on

namespace
{
struct listening_t
{
  vio::event_loop_t *loop = nullptr;
  std::function<void(const page::pinch_t &)> pinched;
  std::function<void()> moved;
};
listening_t listening;
} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE void page_pinched(double x, double y, double dx, double dy, double factor, double turn)
{
  if (!listening.loop)
    return;
  listening.loop->run_in_loop(
    [pinch = page::pinch_t{x, y, dx, dy, factor, turn}]
    {
      if (listening.pinched)
        listening.pinched(pinch);
    });
}

extern "C" EMSCRIPTEN_KEEPALIVE void page_moved()
{
  if (!listening.loop)
    return;
  listening.loop->run_in_loop(
    []
    {
      if (listening.moved)
        listening.moved();
    });
}

namespace page
{
std::optional<tessera::view_t> place(tessera::view_t view)
{
  double parts[5] = {};
  if (!page_place(parts))
    return std::nullopt;
  view.zoom = std::clamp(parts[0], 0.0, tessera::view_t::zoom_most);
  // Past these the square of the world ends.
  view.center = tessera::to_world({std::clamp(parts[1], -85.05, 85.05), std::clamp(parts[2], -180.0, 180.0)});
  view.bearing = parts[3] * std::numbers::pi / 180;
  view.pitch = std::clamp(parts[4] * std::numbers::pi / 180, 0.0, tessera::view_t::pitch_most);
  return view;
}

void show(const tessera::view_t &view)
{
  static tessera::view_t last;
  if (view == last)
    return;
  last = view;
  const auto at = tessera::to_lat_lon(view.center);
  page_show(view.zoom, at.lat, at.lon, std::remainder(view.bearing, 2 * std::numbers::pi) * 180 / std::numbers::pi, view.pitch * 180 / std::numbers::pi);
}

listener_t::listener_t(vio::event_loop_t &loop, std::function<void(const pinch_t &)> pinched, std::function<void()> moved)
{
  listening = {&loop, std::move(pinched), std::move(moved)};
  page_listen();
}

listener_t::~listener_t()
{
  page_unlisten();
  listening = {};
}

void failed(const std::string &why)
{
  page_failed(why.c_str());
}

void lost()
{
  page_lost();
}
} // namespace page
