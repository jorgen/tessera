#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "tessera/view.h"

// PMTiles, version 3: all the tiles of a map in one file, which is read a piece at a time. Its directories
// say where each tile is, by its number along a Hilbert curve; those too large for the first one are in
// leaves of their own. github.com/protomaps/PMTiles/blob/main/spec/v3/spec.md
namespace tessera::pmtiles
{
constexpr std::size_t header_bytes = 127;
// The header and the first directory are within so much of the file's start.
constexpr std::size_t start_bytes = 16384;

[[nodiscard]] std::uint64_t number_of(tile_id_t tile) noexcept;

// So many tiles from `first` on have the same bytes. With `run` 0 those are a leaf, and its offset counts
// from where the leaves are.
struct entry_t
{
  std::uint64_t first = 0;
  std::uint64_t offset = 0;
  std::uint32_t size = 0;
  std::uint32_t run = 1;
  friend bool operator==(const entry_t &, const entry_t &) = default;
};
[[nodiscard]] std::vector<std::byte> write_directory(std::span<const entry_t> entries);
[[nodiscard]] std::expected<std::vector<entry_t>, std::string> read_directory(std::span<const std::byte> bytes);
// The entry that has the tile, or the leaf that may have it. Null for none.
[[nodiscard]] const entry_t *find(std::span<const entry_t> entries, std::uint64_t number) noexcept;

struct part_t
{
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
};

struct header_t
{
  part_t root;
  part_t metadata; // JSON
  part_t leaves;
  part_t tiles;
  std::uint64_t addressed = 0; // tiles there are, how many entries that takes, and how many differ
  std::uint64_t entries = 0;
  std::uint64_t contents = 0;
  std::uint8_t type = 2; // PNG
  std::uint8_t zoom_least = 0;
  std::uint8_t zoom_most = 0;
  lat_lon_t low; // the south-west corner of what there is
  lat_lon_t high;
};
[[nodiscard]] std::vector<std::byte> write_header(const header_t &header);
// Only files that have nothing packed but what a tile's own format packs.
[[nodiscard]] std::expected<header_t, std::string> read_header(std::span<const std::byte> bytes);
} // namespace tessera::pmtiles
