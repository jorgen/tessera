#pragma once

#include <coroutine>
#include <utility>

namespace tessera
{
// Coroutines on their way that something has to outlive, and who waits for the last of them.
class jobs_t
{
public:
  void start() noexcept
  {
    ++_running;
  }
  // The last thing a job does: what waits may take away all it used.
  void finish()
  {
    if (--_running == 0 && _waiting)
      std::exchange(_waiting, {}).resume();
  }

  [[nodiscard]] auto all_done() noexcept
  {
    struct wait_t
    {
      jobs_t &jobs;
      [[nodiscard]] bool await_ready() const noexcept
      {
        return jobs._running == 0;
      }
      void await_suspend(std::coroutine_handle<> handle) const noexcept
      {
        jobs._waiting = handle;
      }
      void await_resume() const noexcept
      {
      }
    };
    return wait_t{*this};
  }

private:
  int _running = 0;
  std::coroutine_handle<> _waiting;
};
} // namespace tessera
