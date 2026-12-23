#include "convert/terrain_png.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>

#include <libdeflate.h>

#include "terrain.h"

namespace tessera::convert
{
namespace
{
constexpr std::size_t row_bytes = std::size_t(terrain_side) * 3;

void number(std::vector<std::byte> &out, std::uint32_t value)
{
  for (const int shift : {24, 16, 8, 0})
    out.push_back(std::byte(value >> shift));
}

void chunk(std::vector<std::byte> &out, const char (&name)[5], std::span<const std::uint8_t> body)
{
  number(out, std::uint32_t(body.size()));
  const auto start = out.size();
  const auto *letters = reinterpret_cast<const std::byte *>(name);
  out.insert(out.end(), letters, letters + 4);
  const auto bytes = std::as_bytes(body);
  out.insert(out.end(), bytes.begin(), bytes.end());
  number(out, libdeflate_crc32(0, &out[start], out.size() - start));
}

int paeth(int left, int up, int corner)
{
  const int to_left = std::abs(up - corner);
  const int to_up = std::abs(left - corner);
  const int to_corner = std::abs(left + up - 2 * corner);
  return to_left <= to_up && to_left <= to_corner ? left : to_up <= to_corner ? up : corner;
}
} // namespace

std::vector<std::byte> write_terrain(std::span<const float> heights, int parts)
{
  std::vector<std::uint8_t> rows;
  rows.reserve((row_bytes + 1) * terrain_side);
  std::array<std::uint8_t, row_bytes> above{};
  std::array<std::uint8_t, row_bytes> row{};
  std::array<std::array<std::uint8_t, row_bytes>, 5> tries;
  for (std::size_t y = 0; y < terrain_side; ++y)
  {
    for (std::size_t x = 0; x < terrain_side; ++x)
    {
      const auto value = std::uint32_t(std::lround((double(heights[y * terrain_side + x]) + 32768) * parts)) * std::uint32_t(256 / parts);
      row[x * 3] = std::uint8_t(value >> 16);
      row[x * 3 + 1] = std::uint8_t(value >> 8);
      row[x * 3 + 2] = std::uint8_t(value);
    }
    // The filter that leaves the least, as everybody chooses it.
    std::array<std::uint32_t, 5> left_over{};
    for (std::size_t i = 0; i < row_bytes; ++i)
    {
      const int left = i >= 3 ? row[i - 3] : 0;
      const int up = above[i];
      const int corner = i >= 3 ? above[i - 3] : 0;
      const int guesses[] = {0, left, up, (left + up) / 2, paeth(left, up, corner)};
      for (std::size_t k = 0; k < 5; ++k)
      {
        tries[k][i] = std::uint8_t(row[i] - guesses[k]);
        left_over[k] += std::uint32_t(std::abs(int(std::int8_t(tries[k][i]))));
      }
    }
    const auto best = std::size_t(std::ranges::min_element(left_over) - left_over.begin());
    rows.push_back(std::uint8_t(best));
    rows.insert(rows.end(), tries[best].begin(), tries[best].end());
    above = row;
  }

  // One for each thread, as it is large and made slowly.
  thread_local const std::unique_ptr<libdeflate_compressor, decltype(&libdeflate_free_compressor)> how(libdeflate_alloc_compressor(9), libdeflate_free_compressor);
  std::vector<std::uint8_t> packed(libdeflate_zlib_compress_bound(how.get(), rows.size()));
  packed.resize(libdeflate_zlib_compress(how.get(), rows.data(), rows.size(), packed.data(), packed.size()));

  std::vector<std::byte> out;
  out.reserve(packed.size() + 64);
  for (const int v : {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a})
    out.push_back(std::byte(v));
  chunk(out, "IHDR", std::array<std::uint8_t, 13>{0, 0, 1, 0, 0, 0, 1, 0, 8, 2, 0, 0, 0});
  chunk(out, "IDAT", packed);
  chunk(out, "IEND", {});
  return out;
}
} // namespace tessera::convert
