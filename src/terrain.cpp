#include "terrain.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <string_view>
#include <utility>

#include <vio/operation/work.h>

#include <ft2build.h>
#include FT_GZIP_H
#include FT_SYSTEM_H

namespace tessera
{
namespace
{
// Of 256 KB each.
constexpr std::size_t pictures_most = 64;

std::uint32_t number(std::span<const std::byte> bytes, std::size_t at)
{
  std::uint32_t out = 0;
  for (std::size_t i = 0; i < 4; ++i)
    out = out << 8 | std::to_integer<std::uint32_t>(bytes[at + i]);
  return out;
}

// FreeType has zlib in it, for fonts that are packed.
bool unpack(std::span<const std::byte> from, std::span<std::uint8_t> to)
{
  FT_MemoryRec_ memory{.user = nullptr,
                       .alloc = [](FT_Memory, long size) { return std::malloc(std::size_t(size)); },
                       .free = [](FT_Memory, void *block) { std::free(block); },
                       .realloc = [](FT_Memory, long, long size, void *block) { return std::realloc(block, std::size_t(size)); }};
  FT_ULong size = FT_ULong(to.size());
  return FT_Gzip_Uncompress(&memory, to.data(), &size, reinterpret_cast<const FT_Byte *>(from.data()), FT_ULong(from.size())) == 0 && size == to.size();
}

struct suspended_t
{
  std::vector<std::coroutine_handle<>> &waiting;
  [[nodiscard]] bool await_ready() const noexcept
  {
    return false;
  }
  void await_suspend(std::coroutine_handle<> handle) const
  {
    waiting.push_back(handle);
  }
  void await_resume() const noexcept
  {
  }
};
} // namespace

// Only the kind of PNG these are: 256 pixels each way of 8 bits of red, green and blue.
std::expected<std::vector<float>, std::string> read_terrain(std::span<const std::byte> png)
{
  constexpr std::string_view start("\x89PNG\r\n\x1a\n", 8);
  constexpr std::size_t row_bytes = std::size_t(terrain_side) * 3;
  if (png.size() < 33 || std::memcmp(png.data(), start.data(), start.size()) != 0)
    return std::unexpected("not a PNG");
  if (number(png, 16) != terrain_side || number(png, 20) != terrain_side || png[24] != std::byte(8) || png[25] != std::byte(2) || png[28] != std::byte(0))
    return std::unexpected("a PNG of another kind than heights are in");
  std::vector<std::byte> packed;
  for (std::size_t at = start.size(); at + 12 <= png.size();)
  {
    const std::size_t size = number(png, at);
    if (size > png.size() - at - 12)
      return std::unexpected("a PNG that ends too soon");
    const auto body = png.subspan(at + 8, size);
    if (std::memcmp(png.data() + at + 4, "IDAT", 4) == 0)
      packed.insert(packed.end(), body.begin(), body.end());
    at += size + 12;
  }
  std::vector<std::uint8_t> bytes((row_bytes + 1) * terrain_side);
  if (packed.empty() || !unpack(packed, bytes))
    return std::unexpected("a PNG that cannot be unpacked");

  std::vector<float> out;
  out.reserve(std::size_t(terrain_side) * terrain_side);
  std::array<std::uint8_t, row_bytes> above{};
  for (int y = 0; y < terrain_side; ++y)
  {
    auto *row = bytes.data() + std::size_t(y) * (row_bytes + 1);
    const int filter = *row++;
    if (filter > 4)
      return std::unexpected("a PNG with a filter there is not");
    for (std::size_t i = 0; i < row_bytes; ++i)
    {
      const int left = i >= 3 ? row[i - 3] : 0;
      const int up = above[i];
      const int corner = i >= 3 ? above[i - 3] : 0;
      int guess = 0;
      if (filter == 1)
        guess = left;
      else if (filter == 2)
        guess = up;
      else if (filter == 3)
        guess = (left + up) / 2;
      else if (filter == 4)
      {
        const int to_left = std::abs(up - corner);
        const int to_up = std::abs(left - corner);
        const int to_corner = std::abs(left + up - 2 * corner);
        guess = to_left <= to_up && to_left <= to_corner ? left : to_up <= to_corner ? up : corner;
      }
      row[i] = std::uint8_t(row[i] + guess);
    }
    std::copy_n(row, row_bytes, above.begin());
    for (int x = 0; x < terrain_side; ++x)
    {
      const auto *p = row + x * 3;
      out.push_back(std::max(float(p[0]) * 256 + float(p[1]) + float(p[2]) / 256 - 32768, 0.0f));
    }
  }
  return out;
}

terrain_t::terrain_t(vio::event_loop_t &loop, tile_source_t &source, vio::thread_pool_t &pool)
  : _loop(loop)
  , _source(source)
  , _pool(pool)
{
}

vio::task_t<std::expected<std::shared_ptr<const land_t>, vio::error_t>> terrain_t::land(tile_id_t tile, vio::cancellation_t *cancel)
{
  // All of one tile is from one zoom, the deepest there is where it stands.
  const auto deepest = co_await _source.zoom_most_at(tile, cancel);
  if (!deepest)
    co_return std::unexpected(deepest.error());
  const int zoom = std::clamp(tile.z - 2, 0, std::max(*deepest, 0));
  const int count = 1 << zoom;
  // In pixels of that zoom: where the first of the heights is, and how far it is to the next. A pixel's
  // height is that of its middle.
  const double step = std::exp2(zoom - tile.z) * terrain_side / relief_t::cells;
  const double left = (double(tile.x) * relief_t::cells - 1) * step - 0.5;
  const double top = (double(tile.y) * relief_t::cells - 1) * step - 0.5;
  const double reach = (land_t::wide - 1) * step + 1;
  const int first_x = int(std::floor(left / terrain_side));
  const int first_y = int(std::floor(top / terrain_side));
  const int across = int(std::floor((left + reach) / terrain_side)) - first_x + 1;
  const int down = int(std::floor((top + reach) / terrain_side)) - first_y + 1;
  // All at once, as each may be a second away.
  std::vector<std::shared_ptr<picture_t>> pictures;
  for (int y = first_y; y < first_y + down; ++y)
  {
    // Round the world to the sides; past its ends it goes on as it is there.
    for (int x = first_x; x < first_x + across; ++x)
      pictures.push_back(picture({std::uint8_t(zoom), std::uint32_t((x % count + count) % count), std::uint32_t(std::clamp(y, 0, count - 1))}, cancel));
  }
  // And for all of them, also when one has failed: whoever waits here is what keeps the others' loop.
  for (const auto &one : pictures)
  {
    if (!one->heights && one->why.empty())
      co_await suspended_t{one->waiting};
  }
  for (const auto &one : pictures)
  {
    if (!one->heights)
      co_return std::unexpected(vio::error_t{.code = -1, .msg = one->why});
  }
  const auto pixel = [&](int x, int y)
  {
    y = std::clamp(y, 0, count * terrain_side - 1);
    const int px = x - first_x * terrain_side;
    const int py = y - first_y * terrain_side;
    const auto &from = *pictures[std::size_t(py / terrain_side * across + px / terrain_side)]->heights;
    return from[std::size_t(py % terrain_side * terrain_side + px % terrain_side)];
  };
  auto out = std::make_shared<land_t>();
  out->heights.reserve(std::size_t(land_t::wide) * land_t::wide);
  for (int row = 0; row < land_t::wide; ++row)
  {
    const double y = top + row * step;
    const int y0 = int(std::floor(y));
    const float py = float(y - y0);
    for (int column = 0; column < land_t::wide; ++column)
    {
      const double x = left + column * step;
      const int x0 = int(std::floor(x));
      const float px = float(x - x0);
      out->heights.push_back((pixel(x0, y0) * (1 - px) + pixel(x0 + 1, y0) * px) * (1 - py) + (pixel(x0, y0 + 1) * (1 - px) + pixel(x0 + 1, y0 + 1) * px) * py);
    }
  }
  co_return out;
}

std::shared_ptr<terrain_t::picture_t> terrain_t::picture(tile_id_t tile, vio::cancellation_t *cancel)
{
  auto &found = _pictures[tile];
  const bool fresh = !found;
  if (fresh)
    found = std::make_shared<picture_t>();
  const auto out = found;
  out->used = ++_clock;
  if (fresh)
    load(tile, out, cancel);
  return out;
}

vio::detached_task_t terrain_t::load(tile_id_t tile, std::shared_ptr<picture_t> into, vio::cancellation_t *cancel)
{
  std::string why;
  if (auto bytes = co_await _source.fetch(tile, cancel); !bytes)
  {
    why = bytes.error().msg;
  }
  else if (bytes->empty())
  {
    // Where there is no picture there is nothing but sea.
    into->heights = std::make_shared<const std::vector<float>>(std::size_t(terrain_side) * terrain_side);
  }
  else
  {
    std::vector<std::function<std::expected<heights_t, vio::error_t>()>> work;
    work.emplace_back(
      [data = std::make_shared<const std::vector<std::byte>>(std::move(*bytes))]() -> std::expected<heights_t, vio::error_t>
      {
        auto read = read_terrain(*data);
        if (!read)
          return std::unexpected(vio::error_t{.code = -1, .msg = read.error()});
        return std::make_shared<const std::vector<float>>(std::move(*read));
      });
    auto read = co_await vio::schedule_work<heights_t>(_loop, _pool, std::move(work));
    if (read.front())
      into->heights = std::move(*read.front());
    else
      why = read.front().error().msg;
  }
  if (!into->heights)
  {
    into->why = std::format("{}/{}/{}: {}", tile.z, tile.x, tile.y, why);
    _pictures.erase(tile); // the next to want it asks again
  }
  trim();
  // The last of them may be the last of the map: nothing of this object is touched after.
  for (const auto handle : std::exchange(into->waiting, {}))
    handle.resume();
}

void terrain_t::trim()
{
  while (_pictures.size() > pictures_most)
  {
    auto oldest = _pictures.end();
    for (auto at = _pictures.begin(); at != _pictures.end(); ++at)
    {
      if (at->second->heights && (oldest == _pictures.end() || at->second->used < oldest->second->used))
        oldest = at;
    }
    if (oldest == _pictures.end())
      return;
    _pictures.erase(oldest);
  }
}
} // namespace tessera
