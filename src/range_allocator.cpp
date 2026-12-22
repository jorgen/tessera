#include "range_allocator.h"

#include <cassert>
#include <iterator>

namespace tessera::gpu
{
range_allocator_t::range_allocator_t(std::uint64_t size)
{
  _free.emplace(0, size);
}

std::optional<std::uint64_t> range_allocator_t::allocate(std::uint64_t size, std::uint64_t alignment)
{
  for (auto it = _free.begin(); it != _free.end(); ++it)
  {
    const auto [start, room] = *it;
    const std::uint64_t offset = (start + alignment - 1) & ~(alignment - 1);
    const std::uint64_t taken = offset - start + size;
    if (taken > room)
      continue;
    _free.erase(it);
    if (taken < room)
      _free.emplace(start + taken, room - taken);
    _used.emplace(offset, range_t{start, taken});
    return offset;
  }
  return std::nullopt;
}

void range_allocator_t::free(std::uint64_t offset)
{
  const auto used = _used.find(offset);
  assert(used != _used.end());
  auto [start, size] = used->second;
  _used.erase(used);
  auto next = _free.lower_bound(start);
  if (next != _free.end() && start + size == next->first)
  {
    size += next->second;
    next = _free.erase(next);
  }
  if (next != _free.begin())
  {
    const auto before = std::prev(next);
    if (before->first + before->second == start)
    {
      before->second += size;
      return;
    }
  }
  _free.emplace(start, size);
}
} // namespace tessera::gpu
