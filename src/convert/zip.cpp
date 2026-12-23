#include "convert/zip.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <memory>
#include <span>

#include <libdeflate.h>

namespace tessera::convert
{
namespace
{
constexpr std::uint64_t file_most = 8ull << 30;

std::uint64_t number(std::span<const std::byte> bytes, std::size_t at, int size)
{
  std::uint64_t out = 0;
  if (at > bytes.size() || std::size_t(size) > bytes.size() - at)
    return 0;
  for (int i = 0; i < size; ++i)
    out |= std::to_integer<std::uint64_t>(bytes[at + std::size_t(i)]) << (8 * i);
  return out;
}

bool read(std::ifstream &from, std::uint64_t at, std::span<std::byte> to)
{
  from.clear();
  from.seekg(std::streamoff(at));
  from.read(reinterpret_cast<char *>(to.data()), std::streamsize(to.size()));
  return from.good();
}
} // namespace

std::expected<std::vector<packed_file_t>, std::string> list_zip(const std::filesystem::path &path)
{
  const auto wrong = [&](std::string_view what) { return std::unexpected(std::format("{}: {}", path.string(), what)); };
  std::error_code none;
  const std::uint64_t total = std::filesystem::file_size(path, none);
  std::ifstream from(path, std::ios::binary);
  if (none || !from)
    return wrong("it cannot be opened");
  // The end says where the list is, and a comment of up to 64 KB may come after it.
  std::vector<std::byte> tail(std::min<std::uint64_t>(total, 22 + 65535 + 20));
  if (tail.size() < 22 || !read(from, total - tail.size(), tail))
    return wrong("not a zip archive");
  std::size_t end = tail.size() - 22;
  while (number(tail, end, 4) != 0x06054b50)
  {
    if (end == 0)
      return wrong("not a zip archive, or one that is not all here");
    --end;
  }
  std::uint64_t count = number(tail, end + 10, 2);
  std::uint64_t size = number(tail, end + 12, 4);
  std::uint64_t offset = number(tail, end + 16, 4);
  if (end >= 20 && number(tail, end - 20, 4) == 0x07064b50)
  {
    std::vector<std::byte> large(56);
    if (!read(from, number(tail, end - 12, 8), large) || number(large, 0, 4) != 0x06064b50)
      return wrong("its end is broken");
    count = number(large, 32, 8);
    size = number(large, 40, 8);
    offset = number(large, 48, 8);
  }
  if (offset > total || size > total - offset || size > (1u << 30))
    return wrong("its list of files is broken");
  std::vector<std::byte> list(size);
  if (!read(from, offset, list))
    return wrong("its list of files cannot be read");
  std::vector<packed_file_t> out;
  std::size_t at = 0;
  for (std::uint64_t i = 0; i < count; ++i)
  {
    if (number(list, at, 4) != 0x02014b50 || at + 46 > list.size())
      return wrong("its list of files is broken");
    const auto name_size = std::size_t(number(list, at + 28, 2));
    const auto extra_size = std::size_t(number(list, at + 30, 2));
    const auto comment_size = std::size_t(number(list, at + 32, 2));
    if (at + 46 + name_size + extra_size > list.size())
      return wrong("its list of files is broken");
    packed_file_t file{.in = path};
    file.name.assign(reinterpret_cast<const char *>(&list[at + 46]), name_size);
    file.method = std::uint16_t(number(list, at + 10, 2));
    file.sum = std::uint32_t(number(list, at + 16, 4));
    file.packed = number(list, at + 20, 4);
    file.size = number(list, at + 24, 4);
    file.offset = number(list, at + 42, 4);
    // Those that did not fit are in a field of their own, in this order.
    for (std::size_t extra = at + 46 + name_size, stop = extra + extra_size; extra + 4 <= stop;)
    {
      const auto kind = number(list, extra, 2);
      auto from_here = extra + 4;
      extra = from_here + std::size_t(number(list, extra + 2, 2));
      if (kind != 1)
        continue;
      for (auto *value : {&file.size, &file.packed, &file.offset})
      {
        if (*value == 0xffffffff && from_here + 8 <= extra)
        {
          *value = number(list, from_here, 8);
          from_here += 8;
        }
      }
    }
    at += 46 + name_size + extra_size + comment_size;
    if (!file.name.ends_with('/'))
      out.push_back(std::move(file));
  }
  return out;
}

std::expected<packed_file_t, std::string> lone_file(const std::filesystem::path &path)
{
  std::error_code none;
  const auto size = std::filesystem::file_size(path, none);
  if (none)
    return std::unexpected(std::format("{}: {}", path.string(), none.message()));
  return packed_file_t{.in = path, .name = path.filename().string(), .packed = size, .size = size, .alone = true};
}

std::expected<std::vector<std::byte>, std::string> read_file(const packed_file_t &file)
{
  const auto wrong = [&](std::string_view what) { return std::unexpected(std::format("{}: {}", file.name, what)); };
  if (file.packed > file_most || file.size > file_most)
    return wrong("it is larger than this reads");
  std::ifstream from(file.in, std::ios::binary);
  if (!from)
    return wrong("it cannot be opened");
  std::uint64_t start = 0;
  if (!file.alone)
  {
    std::vector<std::byte> head(30);
    if (!read(from, file.offset, head) || number(head, 0, 4) != 0x04034b50)
      return wrong("it is not where the archive says");
    start = file.offset + 30 + number(head, 26, 2) + number(head, 28, 2);
  }
  std::vector<std::byte> packed(file.packed);
  if (!packed.empty() && !read(from, start, packed))
    return wrong("it cannot be read to its end");
  if (file.alone)
    return packed;
  std::vector<std::byte> out;
  if (file.method == 0)
  {
    out = std::move(packed);
  }
  else if (file.method == 8)
  {
    out.resize(file.size);
    const std::unique_ptr<libdeflate_decompressor, decltype(&libdeflate_free_decompressor)> how(libdeflate_alloc_decompressor(), libdeflate_free_decompressor);
    if (libdeflate_deflate_decompress(how.get(), packed.data(), packed.size(), out.data(), out.size(), nullptr) != LIBDEFLATE_SUCCESS)
      return wrong("it cannot be unpacked");
  }
  else
  {
    return wrong(std::format("it is packed in way {}, which is not read here", file.method));
  }
  if (out.size() != file.size || libdeflate_crc32(0, out.data(), out.size()) != file.sum)
    return wrong("it is damaged");
  return out;
}
} // namespace tessera::convert
