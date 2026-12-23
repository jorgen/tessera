#include "convert/geotiff.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <map>
#include <memory>

#include <libdeflate.h>

namespace tessera::convert
{
namespace
{
struct failure_t
{
  std::string why;
};

struct tiff_t
{
  std::span<const std::byte> bytes;
  bool swapped = false;

  [[nodiscard]] std::span<const std::byte> part(std::uint64_t at, std::uint64_t size) const
  {
    if (at > bytes.size() || size > bytes.size() - at)
      throw failure_t{"it ends too soon"};
    return bytes.subspan(at, size);
  }
  template <typename T>
  [[nodiscard]] T number(std::uint64_t at) const
  {
    T out;
    std::memcpy(&out, part(at, sizeof(T)).data(), sizeof(T));
    if constexpr (sizeof(T) > 1)
      return swapped ? std::bit_cast<T>(turned(std::bit_cast<std::array<std::byte, sizeof(T)>>(out))) : out;
    return out;
  }
  template <std::size_t size>
  static std::array<std::byte, size> turned(std::array<std::byte, size> from)
  {
    std::ranges::reverse(from);
    return from;
  }
};

struct field_t
{
  int type = 0;
  std::uint32_t count = 0;
  std::uint64_t at = 0;
};

struct fields_t
{
  const tiff_t &file;
  std::map<int, field_t> all;

  [[nodiscard]] std::uint32_t count(int tag) const
  {
    const auto found = all.find(tag);
    return found == all.end() ? 0 : found->second.count;
  }
  [[nodiscard]] double at(int tag, std::uint32_t index = 0) const
  {
    const auto &field = all.at(tag);
    if (index >= field.count)
      throw failure_t{std::format("tag {} is too short", tag)};
    switch (field.type)
    {
    case 1:
      return file.number<std::uint8_t>(field.at + index);
    case 3:
      return file.number<std::uint16_t>(field.at + index * 2ull);
    case 4:
      return file.number<std::uint32_t>(field.at + index * 4ull);
    case 11:
      return file.number<float>(field.at + index * 4ull);
    case 12:
      return file.number<double>(field.at + index * 8ull);
    default:
      throw failure_t{std::format("tag {} is of a type that is not read here", tag)};
    }
  }
  [[nodiscard]] int whole(int tag, int otherwise) const
  {
    return count(tag) > 0 ? int(at(tag)) : otherwise;
  }
};

fields_t fields_of(const tiff_t &file)
{
  if (file.number<std::uint16_t>(2) != 42)
    throw failure_t{"not a TIFF, or a BigTIFF, which is not read here"};
  const auto directory = file.number<std::uint32_t>(4);
  fields_t out{file, {}};
  const int count = file.number<std::uint16_t>(directory);
  for (int i = 0; i < count; ++i)
  {
    const auto at = directory + 2 + std::uint64_t(i) * 12;
    field_t field{.type = file.number<std::uint16_t>(at + 2), .count = file.number<std::uint32_t>(at + 4), .at = at + 8};
    constexpr int sizes[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
    const std::uint64_t size = field.type < 13 ? std::uint64_t(sizes[field.type]) * field.count : 0;
    if (size > 4)
      field.at = file.number<std::uint32_t>(at + 8);
    (void)file.part(field.at, size);
    out.all[file.number<std::uint16_t>(at)] = field;
  }
  return out;
}

// LZW as TIFF has it: the highest bit first, and codes that grow one early. What a code stands for has
// always been written before, so it is copied from there.
bool unpack_lzw(std::span<const std::byte> from, std::span<std::byte> to)
{
  struct string_t
  {
    std::uint32_t at;
    std::uint32_t size;
  };
  std::vector<string_t> strings(4097);
  std::uint32_t next = 258;
  int width = 9;
  std::uint64_t bits = 0;
  int have = 0;
  std::size_t in = 0;
  std::uint32_t out = 0;
  string_t last{0, 0};
  for (;;)
  {
    while (have < width)
    {
      if (in >= from.size())
        return out == to.size(); // some do not say that they end
      bits = bits << 8 | std::to_integer<std::uint64_t>(from[in++]);
      have += 8;
    }
    const auto code = std::uint32_t(bits >> (have - width)) & ((1u << width) - 1);
    have -= width;
    if (code == 257)
      return out == to.size();
    if (code == 256)
    {
      next = 258;
      width = 9;
      last.size = 0;
      continue;
    }
    const std::uint32_t start = out;
    if (code < 256)
    {
      if (out >= to.size())
        return false;
      to[out++] = std::byte(code);
    }
    else
    {
      // The one that is only now being made is the last one and its own first.
      const auto string = code < next ? strings[code] : string_t{last.at, last.size + 1};
      if (code > next || last.size == 0 || string.size > to.size() - out)
        return false;
      for (std::uint32_t i = 0; i < string.size; ++i)
        to[out + i] = to[string.at + i];
      out += string.size;
    }
    if (last.size > 0 && next < 4096)
    {
      strings[next++] = {last.at, last.size + 1};
      width = next + 1 >= 2048 ? 12 : next + 1 >= 1024 ? 11 : next + 1 >= 512 ? 10 : 9;
    }
    last = {start, out - start};
  }
}

// How the numbers of a row were made to differ less, undone.
void unguess(std::span<std::byte> row, int predictor)
{
  constexpr std::size_t size = 4;
  const std::size_t count = row.size() / size;
  if (predictor == 2)
  {
    std::uint32_t last = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
      std::uint32_t value;
      std::memcpy(&value, &row[i * size], size);
      last += value;
      std::memcpy(&row[i * size], &last, size);
    }
  }
  else if (predictor == 3)
  {
    // All the highest bytes first, then all the next; each the difference to the one before.
    for (std::size_t i = 1; i < row.size(); ++i)
      row[i] = std::byte(std::to_integer<int>(row[i]) + std::to_integer<int>(row[i - 1]));
    const std::vector<std::byte> apart(row.begin(), row.end());
    for (std::size_t i = 0; i < count; ++i)
    {
      for (std::size_t b = 0; b < size; ++b)
        row[i * size + b] = apart[(size - 1 - b) * count + i];
    }
  }
}

void place(const fields_t &fields, grid_t &out)
{
  if (fields.count(33550) < 2 || fields.count(33922) < 6 || fields.count(34735) < 4)
    throw failure_t{"it does not say where it is"};
  if (fields.at(33550, 0) != fields.at(33550, 1) || fields.at(33550, 0) <= 0)
    throw failure_t{"its heights are not as far apart both ways"};
  out.step = fields.at(33550, 0);
  bool on_points = false;
  const auto keys = std::uint32_t(fields.at(34735, 3));
  for (std::uint32_t i = 1; i <= keys; ++i)
  {
    const int key = int(fields.at(34735, i * 4));
    const int value = int(fields.at(34735, i * 4 + 3));
    if (key == 1025)
      on_points = value == 2;
    // ETRS89 and WGS 84: the same to half a metre or so.
    if (key == 3072)
      out.zone = value >= 25828 && value <= 25838 ? value - 25800 : value >= 32601 && value <= 32660 ? value - 32600 : 0;
  }
  if (out.zone == 0)
    throw failure_t{"it is not in a zone of UTM north of the equator, by its EPSG code"};
  const double half = on_points ? 0 : 0.5;
  out.east = fields.at(33922, 3) + (half - fields.at(33922, 0)) * out.step;
  out.north = fields.at(33922, 4) - (half - fields.at(33922, 1)) * out.step;
}

grid_t read(std::span<const std::byte> bytes, bool heights)
{
  tiff_t file{bytes};
  const auto order = file.number<std::uint8_t>(0);
  if ((order != 'I' && order != 'M') || file.number<std::uint8_t>(1) != order)
    throw failure_t{"not a TIFF"};
  file.swapped = (order == 'I') != (std::endian::native == std::endian::little);
  const auto fields = fields_of(file);
  grid_t out;
  out.width = fields.whole(256, 0);
  out.height = fields.whole(257, 0);
  if (out.width <= 0 || out.height <= 0 || out.width > 1 << 17 || out.height > 1 << 17)
    throw failure_t{"it has no size, or one that is not read here"};
  if (fields.whole(258, 1) != 32 || fields.whole(339, 1) != 3 || fields.whole(277, 1) != 1)
    throw failure_t{"its numbers are not 32-bit floating point, one to a pixel"};
  place(fields, out);
  if (!heights)
    return out;

  const int packing = fields.whole(259, 1);
  const int predictor = fields.whole(317, 1);
  if ((packing != 1 && packing != 5 && packing != 8 && packing != 32946) || predictor < 1 || predictor > 3)
    throw failure_t{std::format("it is packed in way {} with predictor {}, which is not read here", packing, predictor)};
  if (file.swapped && predictor == 2)
    throw failure_t{"its numbers are the other way round and packed as differences, which is not read here"};
  const bool tiled = fields.count(322) > 0;
  const int wide = tiled ? fields.whole(322, 0) : out.width;
  const int high = tiled ? fields.whole(323, 0) : std::min(fields.whole(278, out.height), out.height);
  if (wide <= 0 || high <= 0 || wide > 1 << 17 || high > 1 << 17)
    throw failure_t{"its parts have no size"};
  float missing = std::nanf("");
  if (fields.count(42113) > 0)
  {
    const auto &field = fields.all.at(42113);
    const auto text = file.part(field.at, field.count);
    missing = float(std::atof(std::string(reinterpret_cast<const char *>(text.data()), text.size()).c_str()));
  }
  out.heights.assign(std::size_t(out.width) * std::size_t(out.height), grid_t::none);
  const std::unique_ptr<libdeflate_decompressor, decltype(&libdeflate_free_decompressor)> how(libdeflate_alloc_decompressor(), libdeflate_free_decompressor);
  std::vector<std::byte> room(std::size_t(wide) * std::size_t(high) * 4);
  const int across = (out.width + wide - 1) / wide;
  const int down = (out.height + high - 1) / high;
  for (int part = 0; part < across * down; ++part)
  {
    const auto from = file.part(std::uint64_t(fields.at(tiled ? 324 : 273, std::uint32_t(part))), std::uint64_t(fields.at(tiled ? 325 : 279, std::uint32_t(part))));
    if (from.empty())
      continue; // left out, as there is nothing in it
    const int top = part / across * high;
    const int left = part % across * wide;
    const int rows = tiled ? high : std::min(high, out.height - top);
    const auto to = std::span(room).first(std::size_t(wide) * std::size_t(rows) * 4);
    bool good = true;
    if (packing == 1)
    {
      good = from.size() >= to.size();
      if (good)
        std::ranges::copy(from.first(to.size()), to.begin());
    }
    else if (packing == 5)
    {
      good = unpack_lzw(from, to);
    }
    else
    {
      good = libdeflate_zlib_decompress(how.get(), from.data(), from.size(), to.data(), to.size(), nullptr) == LIBDEFLATE_SUCCESS;
    }
    if (!good)
      throw failure_t{std::format("part {} of it cannot be unpacked", part)};
    for (int y = 0; y < rows && top + y < out.height; ++y)
    {
      const auto row = to.subspan(std::size_t(y) * std::size_t(wide) * 4, std::size_t(wide) * 4);
      unguess(row, predictor);
      auto *line = &out.heights[std::size_t(top + y) * std::size_t(out.width) + std::size_t(left)];
      for (int x = 0; x < wide && left + x < out.width; ++x)
      {
        std::uint32_t bits;
        std::memcpy(&bits, &row[std::size_t(x) * 4], 4);
        // Predictor 3 has said which byte is which.
        const float value = std::bit_cast<float>(file.swapped && predictor != 3 ? std::byteswap(bits) : bits);
        line[x] = std::isfinite(value) && value != missing && value > -12000 && value < 9000 ? value : grid_t::none;
      }
    }
  }
  return out;
}
} // namespace

std::expected<grid_t, std::string> read_geotiff(std::span<const std::byte> bytes, bool heights)
{
  try
  {
    return read(bytes, heights);
  }
  catch (const failure_t &failure)
  {
    return std::unexpected(failure.why);
  }
}
} // namespace tessera::convert
