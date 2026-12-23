#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <random>
#include <vector>

#include <vio/run.h>

#include "convert/copy.h"
#include "convert/coverage.h"
#include "convert/geotiff.h"
#include "convert/heights.h"
#include "convert/terrain_png.h"
#include "convert/zip.h"
#include "terrain.h"
#include "tessera/archive.h"
#include "tessera/utm.h"

using namespace tessera;
using namespace tessera::convert;

namespace
{
using bytes_t = std::vector<std::uint8_t>;

void put(bytes_t &out, std::uint64_t value, int size)
{
  for (int i = 0; i < size; ++i)
    out.push_back(std::uint8_t(value >> (8 * i)));
}

// LZW as TIFF has it, slowly.
bytes_t pack_lzw(const bytes_t &from)
{
  bytes_t out;
  std::uint32_t bits = 0;
  int have = 0;
  int width = 9;
  const auto code = [&](std::uint32_t value)
  {
    bits = bits << width | value;
    for (have += width; have >= 8; have -= 8)
      out.push_back(std::uint8_t(bits >> (have - 8)));
  };
  std::vector<bytes_t> strings;
  bytes_t last;
  code(256);
  const auto number = [&](const bytes_t &string) -> int
  {
    if (string.size() == 1)
      return string[0];
    const auto found = std::ranges::find(strings, string);
    return found == strings.end() ? -1 : 258 + int(found - strings.begin());
  };
  for (const auto byte : from)
  {
    auto longer = last;
    longer.push_back(byte);
    if (number(longer) >= 0)
    {
      last = std::move(longer);
      continue;
    }
    code(std::uint32_t(number(last)));
    strings.push_back(longer);
    const auto next = strings.size() + 258;
    width = next >= 2048 ? 12 : next >= 1024 ? 11 : next >= 512 ? 10 : 9;
    if (next == 4095)
    {
      code(256);
      strings.clear();
      width = 9;
    }
    last = {byte};
  }
  code(std::uint32_t(number(last)));
  strings.emplace_back();
  const auto next = strings.size() + 258;
  width = next >= 2048 ? 12 : next >= 1024 ? 11 : next >= 512 ? 10 : 9;
  code(257);
  if (have > 0)
    out.push_back(std::uint8_t(bits << (8 - have)));
  return out;
}

// A GeoTIFF in tiles of 64 pixels, in zone 33, whose north-west corner is at `east`, `north`.
bytes_t tiff_of(int width, int height, double step, double east, double north, const std::function<float(int, int)> &value, bool lzw)
{
  std::vector<bytes_t> parts;
  for (int top = 0; top < height; top += 64)
  {
    for (int left = 0; left < width; left += 64)
    {
      bytes_t part;
      for (int y = top; y < top + 64; ++y)
      {
        for (int x = left; x < left + 64; ++x)
          put(part, std::bit_cast<std::uint32_t>(x < width && y < height ? value(x, y) : 0.0f), 4);
      }
      parts.push_back(lzw ? pack_lzw(part) : part);
    }
  }
  bytes_t out = {'I', 'I', 42, 0, 8, 0, 0, 0};
  constexpr int fields = 14;
  bytes_t after;
  const std::size_t body = 8 + 2 + fields * 12 + 4;
  put(out, fields, 2);
  const auto field = [&](int tag, int type, std::uint32_t count, const bytes_t &data)
  {
    put(out, std::uint64_t(tag), 2);
    put(out, std::uint64_t(type), 2);
    put(out, count, 4);
    if (data.size() <= 4)
    {
      out.insert(out.end(), data.begin(), data.end());
      put(out, 0, int(4 - data.size()));
      return;
    }
    put(out, body + after.size(), 4);
    after.insert(after.end(), data.begin(), data.end());
  };
  const auto whole = [&](int tag, int number)
  {
    bytes_t data;
    put(data, std::uint64_t(number), 2);
    field(tag, 3, 1, data);
  };
  const auto doubles = [&](int tag, std::initializer_list<double> values)
  {
    bytes_t data;
    for (const double v : values)
      put(data, std::bit_cast<std::uint64_t>(v), 8);
    field(tag, 12, std::uint32_t(values.size()), data);
  };
  whole(256, width);
  whole(257, height);
  whole(258, 32);
  whole(259, lzw ? 5 : 1);
  whole(277, 1);
  whole(322, 64);
  whole(323, 64);
  bytes_t offsets;
  bytes_t sizes;
  // The parts come after all else, and that is so long: fields that do not fit, below.
  std::size_t at = body + parts.size() * 8 + 24 + 48 + 24 + 7;
  for (const auto &part : parts)
  {
    put(offsets, at, 4);
    put(sizes, part.size(), 4);
    at += part.size();
  }
  if (parts.size() == 1)
    offsets = {std::uint8_t(body + 24 + 48 + 24 + 7), std::uint8_t((body + 24 + 48 + 24 + 7) >> 8), 0, 0};
  field(324, 4, std::uint32_t(parts.size()), offsets);
  field(325, 4, std::uint32_t(parts.size()), sizes);
  whole(339, 3);
  doubles(33550, {step, step, 0});
  doubles(33922, {0, 0, 0, east, north, 0});
  bytes_t keys;
  for (const int v : {1, 1, 0, 2, 1025, 0, 1, 1, 3072, 0, 1, 25833})
    put(keys, std::uint64_t(v), 2);
  field(34735, 3, 12, keys);
  field(42113, 2, 7, {'-', '3', '2', '7', '6', '7', 0});
  put(out, 0, 4);
  out.insert(out.end(), after.begin(), after.end());
  for (const auto &part : parts)
    out.insert(out.end(), part.begin(), part.end());
  return out;
}

std::span<const std::byte> view(const bytes_t &bytes)
{
  return std::as_bytes(std::span(bytes));
}
} // namespace

TEST_CASE("geotiff: heights as they were put in, bare and packed")
{
  // Noise fills the table of LZW, and a level part repeats what is only being made.
  const auto value = [](int x, int y) -> float
  {
    if (x > 90 && y < 20)
      return -32767;
    std::minstd_rand noise(std::uint32_t(x * 7919 + y * 104729 + 1));
    noise.discard(3);
    return x < 40 ? 12.5f : float(noise() % 100000) / 16;
  };
  for (const bool lzw : {false, true})
  {
    CAPTURE(lzw);
    const auto file = tiff_of(100, 70, 10, 200000, 6700000, value, lzw);
    const auto grid = read_geotiff(view(file));
    REQUIRE_MESSAGE(grid, grid.error());
    CHECK(grid->width == 100);
    CHECK(grid->height == 70);
    CHECK(grid->zone == 33);
    CHECK(grid->step == 10);
    CHECK(grid->east == 200005);
    CHECK(grid->north == 6699995);
    int wrong = 0;
    for (int y = 0; y < 70; ++y)
    {
      for (int x = 0; x < 100; ++x)
      {
        const float want = value(x, y);
        wrong += grid->heights[std::size_t(y * 100 + x)] != (want == -32767 ? grid_t::none : want);
      }
    }
    CHECK(wrong == 0);
    // However it is cut short it is refused, and nothing outside is read.
    for (std::size_t size = 0; size < file.size() - 1; size += 97)
      CHECK_FALSE(read_geotiff(view(file).first(size)));
  }
}

TEST_CASE("terrain: what is written is what is read")
{
  std::vector<float> heights(std::size_t(terrain_side) * terrain_side);
  for (std::size_t i = 0; i < heights.size(); ++i)
    heights[i] = float(1000 + 900 * std::sin(double(i % terrain_side) / 20) * std::cos(double(i / terrain_side) / 30));
  for (const int parts : {1, 8, 256})
  {
    const auto back = read_terrain(write_terrain(heights, parts));
    REQUIRE(back);
    float most = 0;
    for (std::size_t i = 0; i < heights.size(); ++i)
      most = std::max(most, std::abs((*back)[i] - heights[i]));
    CHECK(most <= 0.5f / float(parts) + 0.001f);
  }
}

TEST_CASE("coverage: two that meet are one, and it ends before the heights do")
{
  const auto level = [](double east, int width)
  { return grid_t{.width = width, .height = 1000, .zone = 33, .step = 10, .east = east + 5, .north = 6709995, .heights = std::vector<float>(std::size_t(width) * 1000, 1.0f)}; };
  // They meet in the middle of a cell.
  auto left = level(200000, 510);
  const auto right = level(205100, 490);
  coverage_t both({cells_of(left), cells_of(right)}, 1000);
  CHECK(both.weight({205100, 6705000}) == 1);
  CHECK(both.weight({200000, 6705000}) == 0);
  CHECK(both.weight({200150, 6705000}) == 0);
  CHECK(both.weight({200700, 6705000}) > 0);
  CHECK(both.weight({200700, 6705000}) < 1);
  CHECK(both.weight({190000, 6705000}) == 0);
  left.heights[500 * 510 + 250] = grid_t::none;
  coverage_t hole({cells_of(left), cells_of(right)}, 1000);
  CHECK(hole.weight({202505, 6704995}) == 0);
  CHECK(hole.weight({205100, 6705000}) == 1);
}

namespace
{
// Level everywhere, at 100 metres.
struct level_source_t final : tile_source_t
{
  int asked = 0;
  [[nodiscard]] int zoom_most() const noexcept override
  {
    return 15;
  }
  vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t, vio::cancellation_t *) override
  {
    ++asked;
    co_return write_terrain(std::vector<float>(std::size_t(terrain_side) * terrain_side, 100.0f), 1);
  }
};
} // namespace

TEST_CASE("heights: a country's go into the world's, and nothing shows where they do")
{
  const auto folder = std::filesystem::temp_directory_path() / "tessera_test_heights";
  std::filesystem::remove_all(folder);
  std::filesystem::create_directories(folder);
  // 20 km each way in two files of 40 m, going up to the east by 1 in 100 from 300 metres.
  const auto rise = [](double east) { return 300 + (east - 200000) / 100; };
  std::vector<packed_file_t> files;
  for (int i = 0; i < 2; ++i)
  {
    const double east = 200000 + i * 10000;
    const auto bytes = tiff_of(250, 500, 40, east, 6700000, [&](int x, int) { return float(rise(east + 40 * (x + 0.5))); }, false);
    const auto path = folder / std::format("{}.tif", i);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    files.push_back(*lone_file(path));
  }
  vio::run(
    [&](vio::event_loop_t &loop) -> vio::task_t<void>
    {
      level_source_t world;
      heights_config_t config{.files = files, .to = folder / "out.pmtiles", .world = &world, .over = 2000, .credit = "© Somebody", .jobs = 2};
      const auto made = co_await convert_heights(loop, config);
      REQUIRE_MESSAGE(made, made.error());
      CHECK(made->files == 2);
      CHECK(made->mixed > 0);
      CHECK(made->mixed == std::uint64_t(world.asked));
      CHECK_FALSE(co_await convert_heights(loop, config)); // it is there now

      const auto archive = co_await open_archive(loop, (folder / "out.pmtiles").string());
      REQUIRE_MESSAGE(archive, archive.error());
      CHECK((*archive)->credit() == "© Somebody");
      CHECK((*archive)->zoom_most() == made->zoom_most);
      const auto at = [&](utm_t place, int zoom) -> vio::task_t<double>
      {
        const auto where = to_world(from_utm(place, 33));
        const double count = std::exp2(zoom);
        const tile_id_t tile{std::uint8_t(zoom), std::uint32_t(where.x * count), std::uint32_t(where.y * count)};
        const auto bytes = co_await (*archive)->fetch(tile, nullptr);
        REQUIRE(bytes);
        if (bytes->empty())
          co_return -1;
        const auto heights = read_terrain(*bytes);
        REQUIRE(heights);
        co_return (*heights)[std::size_t((where.y * count - tile.y) * terrain_side) * terrain_side + std::size_t((where.x * count - tile.x) * terrain_side)];
      };
      for (int zoom = 8; zoom <= made->zoom_most; ++zoom)
      {
        CAPTURE(zoom);
        // Within a pixel of where it is asked for, and where the two files meet too.
        const double pixel = 156543.0 * 0.5 * std::exp2(-zoom) / 100 + 0.2;
        for (const double east : {206000.0, 209990.0, 210010.0, 214000.0})
          CHECK(std::abs(co_await at({east, 6690000}, zoom) - rise(east)) < pixel);
      }
      const int zoom = made->zoom_most;
      CHECK(co_await at({200500, 6690000}, zoom) == 100);
      const double between = co_await at({202200, 6690000}, zoom);
      CHECK(between > 110);
      CHECK(between < 300);
      CHECK(co_await at({150000, 6690000}, zoom) == -1);
      // At the sides of the tiles there are, it is the world's: so nothing shows where the next is not there.
      for (double north = 6679000; north < 6701000; north += 50)
      {
        for (const double east : {199900.0, 220100.0})
        {
          const double height = co_await at({east, north}, zoom);
          CHECK((height == -1 || height == 100));
        }
      }

      // The same as objects.
      copy_config_t copy{.from = folder / "out.pmtiles", .to = (folder / "objects").string()};
      const auto copied = co_await copy_to_objects(loop, copy);
      REQUIRE_MESSAGE(copied, copied.error());
      CHECK(copied->objects == made->contents + 2); // a leaf, and the manifest
      CHECK_FALSE(co_await copy_to_objects(loop, copy)); // there are some now
      const auto objects = co_await open_archive(loop, copy.to);
      REQUIRE_MESSAGE(objects, objects.error());
      CHECK((*objects)->credit() == "© Somebody");
      std::uint64_t same = 0;
      const auto middle = to_world(from_utm({210000, 6690000}, 33));
      for (int z = 5; z <= zoom; ++z)
      {
        const int x = int(middle.x * std::exp2(z));
        const int y = int(middle.y * std::exp2(z));
        for (int i = 0; i < 225; ++i)
        {
          const tile_id_t tile{std::uint8_t(z), std::uint32_t(x + i % 15 - 7), std::uint32_t(y + i / 15 - 7)};
          const auto one = co_await (*archive)->fetch(tile, nullptr);
          const auto other = co_await (*objects)->fetch(tile, nullptr);
          REQUIRE(one);
          REQUIRE(other);
          CHECK(*one == *other);
          same += !one->empty();
        }
      }
      CHECK(same == made->tiles);
      // One that was stopped has no manifest, and lacks some.
      std::filesystem::remove(folder / "objects" / "manifest");
      std::filesystem::remove(folder / "objects" / "data" / "00000003");
      CHECK_FALSE(co_await open_archive(loop, copy.to));
      copy.resume = true;
      const auto again = co_await copy_to_objects(loop, copy);
      REQUIRE_MESSAGE(again, again.error());
      CHECK(again->left_out == made->contents - 1);
      CHECK(again->objects == 3);
      CHECK(co_await open_archive(loop, copy.to));
    });
  std::filesystem::remove_all(folder);
}
