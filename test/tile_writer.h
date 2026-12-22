#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Writes vector tiles, so that what the tests read is stated where they read it.
namespace writer
{
using bytes_t = std::vector<std::byte>;

inline void varint(bytes_t &out, std::uint64_t value)
{
  for (; value >= 0x80; value >>= 7)
    out.push_back(std::byte(value | 0x80));
  out.push_back(std::byte(value));
}

inline void field(bytes_t &out, int number, std::uint64_t value)
{
  varint(out, std::uint64_t(number) << 3);
  varint(out, value);
}

inline void field(bytes_t &out, int number, std::span<const std::byte> value)
{
  varint(out, std::uint64_t(number) << 3 | 2);
  varint(out, value.size());
  out.insert(out.end(), value.begin(), value.end());
}

inline void field(bytes_t &out, int number, std::string_view value)
{
  field(out, number, std::as_bytes(std::span(value)));
}

struct xy_t
{
  int x;
  int y;
};
using part_t = std::vector<xy_t>;

inline std::uint64_t zigzag(int value)
{
  return std::uint32_t((value << 1) ^ (value >> 31));
}

// type: 1 points, 2 lines, 3 polygons.
inline bytes_t geometry(int type, const std::vector<part_t> &parts)
{
  bytes_t out;
  xy_t at{0, 0};
  const auto go = [&](xy_t to)
  {
    varint(out, zigzag(to.x - at.x));
    varint(out, zigzag(to.y - at.y));
    at = to;
  };
  for (const auto &part : parts)
  {
    varint(out, 1 << 3 | 1);
    go(part.front());
    if (part.size() > 1)
    {
      varint(out, (part.size() - 1) << 3 | 2);
      for (std::size_t i = 1; i < part.size(); ++i)
        go(part[i]);
    }
    if (type == 3)
      varint(out, 1 << 3 | 7);
  }
  return out;
}

struct layer_t
{
  std::string name;
  int extent = 4096;
  bytes_t features;
  std::vector<std::string> keys;
  std::vector<bytes_t> values;

  static bytes_t text(std::string_view value)
  {
    bytes_t out;
    field(out, 1, value);
    return out;
  }
  static bytes_t number(std::uint64_t value)
  {
    bytes_t out;
    field(out, 5, value);
    return out;
  }
  static bytes_t flag(bool value)
  {
    bytes_t out;
    field(out, 7, std::uint64_t(value));
    return out;
  }

  void add(int type, const std::vector<part_t> &parts, const std::vector<std::pair<std::string, bytes_t>> &tags = {})
  {
    bytes_t indices;
    for (const auto &[key, value] : tags)
    {
      varint(indices, keys.size());
      varint(indices, values.size());
      keys.push_back(key);
      values.push_back(value);
    }
    bytes_t feature;
    field(feature, 2, indices);
    field(feature, 3, std::uint64_t(type));
    field(feature, 4, geometry(type, parts));
    field(features, 2, feature);
  }

  void write(bytes_t &tile) const
  {
    bytes_t out;
    field(out, 15, std::uint64_t(2));
    field(out, 1, std::string_view(name));
    out.insert(out.end(), features.begin(), features.end());
    for (const auto &key : keys)
      field(out, 3, std::string_view(key));
    for (const auto &value : values)
      field(out, 4, value);
    field(out, 5, std::uint64_t(extent));
    field(tile, 3, out);
  }
};
} // namespace writer
