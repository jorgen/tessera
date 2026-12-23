#pragma once

#include <functional>
#include <optional>
#include <string>

#include <vio/event_loop.h>

#include <tessera/view.h>

// The page the viewer is in, when it runs in a browser: its address, which says what is shown so
// that a view can be linked to, two fingers, and what it says when something is wrong.
namespace page
{
// `view` moved to where the address says: #zoom/lat/lon, then /degrees if it is turned, and after those
// /degrees again if it leans back.
[[nodiscard]] std::optional<tessera::view_t> place(tessera::view_t view);
// Puts what is shown in the address, soon and not each time.
void show(const tessera::view_t &view);

// How two fingers moved since the last time. In logical pixels of the window.
struct pinch_t
{
  double x = 0; // between them
  double y = 0;
  double dx = 0;
  double dy = 0;
  double factor = 1; // how much further apart they are
  double turn = 0;   // radians, clockwise
};

// Called from the loop until it goes: `pinched` for two fingers, `moved` when somebody changed the
// address. There is one of these at a time.
class listener_t
{
public:
  listener_t(vio::event_loop_t &loop, std::function<void(const pinch_t &)> pinched, std::function<void()> moved);
  ~listener_t();
  listener_t(const listener_t &) = delete;
  listener_t &operator=(const listener_t &) = delete;
};

// Says so in place of the map.
void failed(const std::string &why);
// The GPU was taken away, as a browser may do with a page that was left alone. A page that had been
// working is loaded again, and comes back to the same view.
void lost();
} // namespace page
