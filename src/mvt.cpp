#include "tessera/mvt.h"

#include <algorithm>
#include <bit>
#include <optional>

namespace tessera::mvt
{
namespace
{
// A protocol buffer message, a field at a time. Whatever does not fit in the bytes there are ends
// the reading and is an error; nothing past them is ever read.
class reader_t
{
public:
  explicit reader_t(std::span<const std::byte> bytes) noexcept
    : _at(bytes.data())
    , _end(bytes.data() + bytes.size())
  {
  }

  // The next field, or false at the end or on an error.
  bool next() noexcept
  {
    if (_at == _end || _bad)
      return false;
    const std::uint64_t key = varint();
    field = std::uint32_t(key >> 3);
    number = 0;
    bytes = {};
    switch (key & 7)
    {
    case 0:
      number = varint();
      break;
    case 1:
      number = fixed(8);
      break;
    case 2: {
      const std::uint64_t size = varint();
      if (size > std::uint64_t(_end - _at))
        _bad = true;
      if (_bad)
        return false;
      bytes = {_at, std::size_t(size)};
      _at += size;
      break;
    }
    case 5:
      number = fixed(4);
      break;
    default:
      _bad = true;
    }
    return !_bad;
  }

  std::uint64_t varint() noexcept
  {
    // Nearly all of a tile is numbers below 128.
    if (_at != _end && std::uint8_t(*_at) < 0x80)
      return std::uint8_t(*_at++);
    std::uint64_t value = 0;
    for (int shift = 0; shift < 64; shift += 7)
    {
      if (_at == _end)
        break;
      const auto byte = std::uint8_t(*_at++);
      value |= std::uint64_t(byte & 0x7f) << shift;
      if (byte < 0x80)
        return value;
    }
    _bad = true;
    return 0;
  }

  [[nodiscard]] bool done() const noexcept
  {
    return _at == _end || _bad;
  }
  [[nodiscard]] bool bad() const noexcept
  {
    return _bad;
  }

  std::uint32_t field = 0;
  std::uint64_t number = 0;
  std::span<const std::byte> bytes;

  [[nodiscard]] std::string_view text() const noexcept
  {
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
  }

private:
  std::uint64_t fixed(int size) noexcept
  {
    std::uint64_t value = 0;
    if (_end - _at < size)
    {
      _bad = true;
      return 0;
    }
    for (int i = 0; i < size; ++i)
      value |= std::uint64_t(*_at++) << (8 * i);
    return value;
  }

  const std::byte *_at;
  const std::byte *_end;
  bool _bad = false;
};

std::int64_t zigzag(std::uint64_t value) noexcept
{
  return std::int64_t(value >> 1) ^ -std::int64_t(value & 1);
}

std::optional<value_t> read_value(std::span<const std::byte> bytes)
{
  value_t value;
  reader_t in(bytes);
  while (in.next())
  {
    switch (in.field)
    {
    case 1:
      value = in.text();
      break;
    case 2:
      value = double(std::bit_cast<float>(std::uint32_t(in.number)));
      break;
    case 3:
      value = std::bit_cast<double>(in.number);
      break;
    case 4:
      value = double(std::int64_t(in.number));
      break;
    case 5:
      value = double(in.number);
      break;
    case 6:
      value = double(zigzag(in.number));
      break;
    case 7:
      value = in.number != 0;
      break;
    default:
      break;
    }
  }
  if (in.bad())
    return std::nullopt;
  return value;
}

bool read_feature(std::span<const std::byte> bytes, feature_t &feature, std::vector<std::uint32_t> &all_tags)
{
  reader_t in(bytes);
  feature.first_tag = std::uint32_t(all_tags.size());
  while (in.next())
  {
    if (in.field == 2)
    {
      reader_t tags(in.bytes);
      while (!tags.done())
        all_tags.push_back(std::uint32_t(tags.varint()));
      if (tags.bad())
        return false;
    }
    else if (in.field == 3 && in.number <= 3)
    {
      feature.type = geometry_t(in.number);
    }
    else if (in.field == 4)
    {
      feature.geometry = in.bytes;
    }
  }
  feature.tag_count = std::uint32_t(all_tags.size()) - feature.first_tag;
  return !in.bad();
}

bool read_layer(std::span<const std::byte> bytes, layer_t &layer)
{
  reader_t in(bytes);
  while (in.next())
  {
    switch (in.field)
    {
    case 1:
      layer.name = in.text();
      break;
    case 2:
      if (!read_feature(in.bytes, layer.features.emplace_back(), layer.tags))
        return false;
      break;
    case 3:
      layer.keys.push_back(in.text());
      break;
    case 4: {
      auto value = read_value(in.bytes);
      if (!value)
        return false;
      layer.values.push_back(*value);
      break;
    }
    case 5:
      layer.extent = std::uint32_t(in.number);
      break;
    default:
      break;
    }
  }
  return !in.bad() && layer.extent > 0;
}
} // namespace

value_t layer_t::find(const feature_t &feature, std::string_view key) const noexcept
{
  const auto mine = tags_of(feature);
  for (std::size_t i = 0; i + 1 < mine.size(); i += 2)
  {
    if (mine[i] < keys.size() && mine[i + 1] < values.size() && keys[mine[i]] == key)
      return values[mine[i + 1]];
  }
  return {};
}

std::expected<std::vector<layer_t>, std::string> read(std::span<const std::byte> bytes)
{
  if (bytes.size() >= 2 && bytes[0] == std::byte{0x1f} && bytes[1] == std::byte{0x8b})
    return std::unexpected("the tile is compressed with gzip, which was not asked for");
  std::vector<layer_t> layers;
  reader_t in(bytes);
  while (in.next())
  {
    if (in.field == 3 && !read_layer(in.bytes, layers.emplace_back()))
      return std::unexpected("a layer of the tile is broken");
  }
  if (in.bad())
    return std::unexpected("the tile is broken");
  return layers;
}

std::expected<void, std::string> read_geometry(const feature_t &feature, parts_t &parts)
{
  parts.keep(0);
  auto &points = parts.points;
  std::size_t start = 0; // of the part at hand
  bool open = false;
  reader_t in(feature.geometry);
  // Unsigned, so that what a broken tile adds up to wraps rather than overflows.
  std::uint32_t x = 0;
  std::uint32_t y = 0;
  while (!in.done())
  {
    const std::uint64_t command = in.varint();
    const std::uint64_t count = command >> 3;
    switch (command & 7)
    {
    case 1:
    case 2:
      for (std::uint64_t i = 0; i < count && !in.done(); ++i)
      {
        x += std::uint32_t(zigzag(in.varint()));
        y += std::uint32_t(zigzag(in.varint()));
        if ((command & 7) == 1)
        {
          if (open)
            parts.ends.push_back(std::uint32_t(points.size()));
          start = points.size();
          open = true;
        }
        if (!open)
          return std::unexpected("a line that starts nowhere");
        // Far outside any tile, and near enough that an area still fits in 64 bits.
        constexpr std::int32_t most = 1 << 24;
        const point_t point{std::clamp(std::int32_t(x), -most, most), std::clamp(std::int32_t(y), -most, most)};
        if (points.size() == start || points.back() != point)
          points.push_back(point);
      }
      break;
    case 7:
      break;
    default:
      return std::unexpected("an unknown geometry command");
    }
  }
  if (in.bad())
    return std::unexpected("broken geometry");
  if (open)
    parts.ends.push_back(std::uint32_t(points.size()));
  return {};
}

std::int64_t signed_area(std::span<const point_t> ring) noexcept
{
  std::int64_t area = 0;
  for (std::size_t i = 0; i < ring.size(); ++i)
  {
    const auto &a = ring[i];
    const auto &b = ring[i + 1 == ring.size() ? 0 : i + 1];
    area += std::int64_t(a.x) * b.y - std::int64_t(b.x) * a.y;
  }
  return area;
}
} // namespace tessera::mvt
