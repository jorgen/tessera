#pragma once

#include <cstdint>
#include <map>
#include <optional>

namespace tessera::gpu
{
// Ranges of one block of memory, first fit. What is freed joins the free ranges beside it.
class range_allocator_t
{
public:
  explicit range_allocator_t(std::uint64_t size);

  // `alignment` is a power of two.
  [[nodiscard]] std::optional<std::uint64_t> allocate(std::uint64_t size, std::uint64_t alignment);
  void free(std::uint64_t offset);

  [[nodiscard]] bool empty() const noexcept
  {
    return _used.empty();
  }

private:
  struct range_t
  {
    std::uint64_t start = 0; // with what was skipped to align it
    std::uint64_t size = 0;
  };
  std::map<std::uint64_t, std::uint64_t> _free; // start to size
  std::map<std::uint64_t, range_t> _used;       // what was given out
};
} // namespace tessera::gpu
