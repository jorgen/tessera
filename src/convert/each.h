#pragma once

#include <cstddef>
#include <functional>

#include <vio/task.h>

namespace tessera::convert
{
// `work` for 0 to count - 1, so many of them at once; done when all are.
[[nodiscard]] vio::task_t<void> each(int at_once, std::size_t count, std::function<vio::task_t<void>(std::size_t)> work);
} // namespace tessera::convert
