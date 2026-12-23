#include "pmtiles.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <string_view>
#include <utility>

namespace tessera::pmtiles
{
namespace
{
constexpr std::string_view file_magic = "PMTiles\x03";
constexpr std::string_view objects_magic = "Tessera\x01";

std::string_view magic_of(layout_t layout)
{
  return layout == layout_t::file ? file_magic : objects_magic;
}

void put(std::vector<std::byte> &out, std::uint64_t value)
{
  for (; value >= 0x80; value >>= 7)
    out.push_back(std::byte(value | 0x80));
  out.push_back(std::byte(value));
}

struct reader_t
{
  std::span<const std::byte> bytes;
  std::size_t at = 0;
  bool good = true;

  std::uint64_t next()
  {
    std::uint64_t out = 0;
    for (int shift = 0; shift < 64; shift += 7)
    {
      if (at >= bytes.size())
        break;
      const auto byte = std::to_integer<std::uint64_t>(bytes[at++]);
      out |= (byte & 0x7f) << shift;
      if (byte < 0x80)
        return out;
    }
    good = false;
    return 0;
  }
};

void fixed(std::byte *to, std::uint64_t value, int size)
{
  for (int i = 0; i < size; ++i)
    to[i] = std::byte(value >> (8 * i));
}

std::uint64_t fixed(const std::byte *from, int size)
{
  std::uint64_t out = 0;
  for (int i = 0; i < size; ++i)
    out |= std::to_integer<std::uint64_t>(from[i]) << (8 * i);
  return out;
}

std::uint32_t degrees(double value)
{
  return std::uint32_t(std::int32_t(std::lround(value * 1e7)));
}

double degrees(const std::byte *from)
{
  return std::int32_t(std::uint32_t(fixed(from, 4))) / 1e7;
}
} // namespace

std::uint64_t number_of(tile_id_t tile) noexcept
{
  std::uint64_t out = ((std::uint64_t(1) << (2 * tile.z)) - 1) / 3; // those of the zooms before
  std::uint32_t x = tile.x;
  std::uint32_t y = tile.y;
  for (std::uint32_t side = tile.z == 0 ? 0 : 1u << (tile.z - 1); side > 0; side >>= 1)
  {
    const std::uint32_t right = x & side ? 1 : 0;
    const std::uint32_t lower = y & side ? 1 : 0;
    out += std::uint64_t(side) * side * ((3 * right) ^ lower);
    if (lower == 0)
    {
      if (right == 1)
      {
        x = side - 1 - (x & (side - 1));
        y = side - 1 - (y & (side - 1));
      }
      std::swap(x, y);
    }
  }
  return out;
}

std::vector<std::byte> write_directory(std::span<const entry_t> entries)
{
  std::vector<std::byte> out;
  put(out, entries.size());
  std::uint64_t last = 0;
  for (const auto &entry : entries)
    put(out, entry.first - std::exchange(last, entry.first));
  for (const auto &entry : entries)
    put(out, entry.run);
  for (const auto &entry : entries)
    put(out, entry.size);
  for (std::size_t i = 0; i < entries.size(); ++i)
  {
    // 0 is right after the one before.
    const bool follows = i > 0 && entries[i].offset == entries[i - 1].offset + entries[i - 1].size;
    put(out, follows ? 0 : entries[i].offset + 1);
  }
  return out;
}

std::expected<std::vector<entry_t>, std::string> read_directory(std::span<const std::byte> bytes)
{
  reader_t from{bytes};
  const auto count = from.next();
  // Each takes four bytes at the least.
  if (!from.good || count > bytes.size() / 4)
    return std::unexpected("a directory that ends too soon");
  std::vector<entry_t> out(count);
  std::uint64_t last = 0;
  for (auto &entry : out)
    entry.first = last += from.next();
  for (auto &entry : out)
    entry.run = std::uint32_t(from.next());
  for (auto &entry : out)
    entry.size = std::uint32_t(from.next());
  for (std::size_t i = 0; i < out.size(); ++i)
  {
    const auto offset = from.next();
    if (offset == 0 && i == 0)
      return std::unexpected("a directory whose first tile is nowhere");
    out[i].offset = offset > 0 ? offset - 1 : out[i - 1].offset + out[i - 1].size;
  }
  if (!from.good)
    return std::unexpected("a directory that ends too soon");
  return out;
}

const entry_t *find(std::span<const entry_t> entries, std::uint64_t number) noexcept
{
  const auto after = std::ranges::upper_bound(entries, number, {}, &entry_t::first);
  if (after == entries.begin())
    return nullptr;
  const auto &entry = *std::prev(after);
  return entry.run == 0 || number - entry.first < entry.run ? &entry : nullptr;
}

std::string leaf_name(std::uint64_t number)
{
  return std::format("index/{:08x}", number);
}

std::string tile_name(std::uint64_t number)
{
  return std::format("data/{:08x}", number);
}

std::vector<std::byte> write_header(const header_t &header, layout_t layout)
{
  const auto magic = magic_of(layout);
  std::vector<std::byte> out(header_bytes);
  std::memcpy(out.data(), magic.data(), magic.size());
  std::size_t at = 8;
  for (const auto &part : {header.root, header.metadata, header.leaves, header.tiles})
  {
    fixed(&out[at], part.offset, 8);
    fixed(&out[at + 8], part.size, 8);
    at += 16;
  }
  fixed(&out[72], header.addressed, 8);
  fixed(&out[80], header.entries, 8);
  fixed(&out[88], header.contents, 8);
  out[96] = std::byte(0); // the tiles are not in the order of their numbers
  out[97] = std::byte(1); // nothing is packed, neither the directories
  out[98] = std::byte(1); // nor the tiles
  out[99] = std::byte(header.type);
  out[100] = std::byte(header.zoom_least);
  out[101] = std::byte(header.zoom_most);
  fixed(&out[102], degrees(header.low.lon), 4);
  fixed(&out[106], degrees(header.low.lat), 4);
  fixed(&out[110], degrees(header.high.lon), 4);
  fixed(&out[114], degrees(header.high.lat), 4);
  out[118] = std::byte(header.zoom_least);
  fixed(&out[119], degrees((header.low.lon + header.high.lon) / 2), 4);
  fixed(&out[123], degrees((header.low.lat + header.high.lat) / 2), 4);
  return out;
}

std::expected<header_t, std::string> read_header(std::span<const std::byte> bytes, layout_t layout)
{
  const auto magic = magic_of(layout);
  if (bytes.size() < header_bytes || std::memcmp(bytes.data(), magic.data(), magic.size()) != 0)
    return std::unexpected(layout == layout_t::file ? "not a PMTiles file of version 3" : "not a manifest of tiles");
  if (bytes[97] != std::byte(1) || bytes[98] != std::byte(1))
    return std::unexpected("a PMTiles file that is packed, which is not read here");
  header_t out;
  std::size_t at = 8;
  for (auto *part : {&out.root, &out.metadata, &out.leaves, &out.tiles})
  {
    *part = {fixed(&bytes[at], 8), fixed(&bytes[at + 8], 8)};
    at += 16;
  }
  out.addressed = fixed(&bytes[72], 8);
  out.entries = fixed(&bytes[80], 8);
  out.contents = fixed(&bytes[88], 8);
  out.type = std::to_integer<std::uint8_t>(bytes[99]);
  out.zoom_least = std::to_integer<std::uint8_t>(bytes[100]);
  out.zoom_most = std::to_integer<std::uint8_t>(bytes[101]);
  out.low = {degrees(&bytes[106]), degrees(&bytes[102])};
  out.high = {degrees(&bytes[114]), degrees(&bytes[110])};
  if (out.root.offset < header_bytes || out.root.size > start_bytes || out.root.offset > start_bytes - out.root.size || out.zoom_least > out.zoom_most || out.zoom_most > 24)
    return std::unexpected("a PMTiles file whose header makes no sense");
  return out;
}
} // namespace tessera::pmtiles
