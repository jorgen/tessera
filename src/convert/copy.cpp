#include "convert/copy.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <vio/objstore/create_object_store.h>

#include "convert/each.h"
#include "pmtiles.h"

namespace tessera::convert
{
namespace
{
std::expected<std::vector<std::byte>, std::string> read(std::ifstream &from, pmtiles::part_t part)
{
  std::vector<std::byte> out(part.size);
  from.clear();
  from.seekg(std::streamoff(part.offset));
  from.read(reinterpret_cast<char *>(out.data()), std::streamsize(out.size()));
  if (!from)
    return std::unexpected("it cannot be read, or ends too soon");
  return out;
}

struct file_t
{
  pmtiles::header_t header;
  std::vector<std::byte> metadata;
  std::vector<pmtiles::entry_t> entries;
};

std::expected<file_t, std::string> read_index(std::ifstream &from)
{
  file_t out;
  const auto start = read(from, {0, pmtiles::header_bytes});
  if (!start)
    return std::unexpected(start.error());
  const auto header = pmtiles::read_header(*start);
  if (!header)
    return std::unexpected(header.error());
  out.header = *header;
  if (header->metadata.size > pmtiles::start_bytes)
    return std::unexpected("it says too much about itself");
  auto metadata = read(from, header->metadata);
  const auto root = read(from, header->root).and_then([](const auto &bytes) { return pmtiles::read_directory(bytes); });
  if (!metadata || !root)
    return std::unexpected(metadata ? root.error() : metadata.error());
  out.metadata = std::move(*metadata);
  for (const auto &entry : *root)
  {
    if (entry.run > 0)
    {
      out.entries.push_back(entry);
      continue;
    }
    const auto leaf = read(from, {header->leaves.offset + entry.offset, entry.size}).and_then([](const auto &bytes) { return pmtiles::read_directory(bytes); });
    if (!leaf)
      return std::unexpected(leaf.error());
    if (std::ranges::any_of(*leaf, [](const auto &one) { return one.run == 0; }))
      return std::unexpected("it has leaves of leaves, which are not read here");
    out.entries.insert(out.entries.end(), leaf->begin(), leaf->end());
  }
  return out;
}

std::vector<std::byte> joined(std::initializer_list<std::span<const std::byte>> parts)
{
  std::vector<std::byte> out;
  for (const auto &part : parts)
    out.insert(out.end(), part.begin(), part.end());
  return out;
}
} // namespace

vio::task_t<std::expected<copy_report_t, std::string>> copy_to_objects(vio::event_loop_t &loop, copy_config_t config)
{
  std::ifstream from(config.from, std::ios::binary);
  auto file = read_index(from);
  if (!file)
    co_return std::unexpected(std::format("{}: {}", config.from.string(), file.error()));

  auto address = config.to;
  std::string how;
  if (const auto at = address.find('?'); address.starts_with("s3://") && at != std::string::npos)
  {
    how = address.substr(at + 1);
    address.resize(at);
  }
  else if (!address.contains("://"))
  {
    std::ranges::replace(address, '\\', '/');
    std::error_code failed;
    std::filesystem::create_directories(address, failed);
    if (failed)
      co_return std::unexpected(std::format("{}: {}", address, failed.message()));
    address = "dir://" + address;
  }
  const auto options = vio::objstore::parse_connection_string(how);
  if (!options)
    co_return std::unexpected(options.error().msg);
  const auto store = vio::objstore::create_io_manager(address, *options, loop);
  if (!store)
    co_return std::unexpected(store.error().msg);
  const auto there = co_await (*store)->object_info(pmtiles::manifest_name);
  if (!there)
    co_return std::unexpected(there.error().msg);
  if (there->exists)
    co_return std::unexpected(std::format("{} has tiles already", config.to));

  // Tiles with the same bytes are one object, and numbered in the order they are in the file.
  std::vector<pmtiles::part_t> objects;
  {
    std::unordered_map<std::uint64_t, std::uint64_t> numbers;
    for (auto &entry : file->entries)
    {
      const auto [found, fresh] = numbers.emplace(entry.offset, objects.size());
      if (fresh)
        objects.push_back({file->header.tiles.offset + entry.offset, entry.size});
      entry.offset = found->second;
    }
  }

  copy_report_t report;
  std::string why;
  const auto send = [&](std::string name, std::vector<std::byte> bytes, const char *type, const char *keep) -> vio::task_t<void>
  {
    const auto size = bytes.size();
    vio::objstore::write_options_t how_to{.content_type = type, .cache_control = keep};
    const auto sent = co_await (*store)->write_object_stream(
      name, size,
      [&bytes](std::uint64_t offset, std::span<std::uint8_t> to) -> vio::task_t<std::expected<std::uint64_t, vio::error_t>>
      {
        std::ranges::copy(std::span(reinterpret_cast<const std::uint8_t *>(bytes.data()) + offset, to.size()), to.begin());
        co_return to.size();
      },
      std::move(how_to));
    if (!sent && why.empty())
      why = std::format("{}: {}", name, sent.error().msg);
    ++report.objects;
    report.bytes += size;
  };
  constexpr const char *for_good = "public, max-age=31536000, immutable";
  co_await each(config.at_once, objects.size(),
                [&](std::size_t i) -> vio::task_t<void>
                {
                  if (!why.empty())
                    co_return;
                  auto name = pmtiles::tile_name(i);
                  bool sent = false;
                  if (config.resume)
                  {
                    const auto info = co_await (*store)->object_info(name);
                    sent = info && info->exists && info->size == objects[i].size;
                  }
                  if (sent)
                  {
                    ++report.left_out;
                  }
                  else
                  {
                    auto bytes = read(from, objects[i]);
                    if (!bytes)
                    {
                      why = bytes.error();
                      co_return;
                    }
                    co_await send(std::move(name), std::move(*bytes), "image/png", for_good);
                  }
                  if (const auto done = report.objects + report.left_out; config.say && done % 5000 == 0)
                    config.say(std::format("{} of {} objects, {:.2f} GB sent", done, objects.size(), double(report.bytes) / 1e9));
                });
  std::vector<pmtiles::entry_t> leaves;
  for (std::size_t i = 0; i < file->entries.size() && why.empty(); i += pmtiles::leaf_entries)
  {
    auto leaf = pmtiles::write_directory(std::span(file->entries).subspan(i, std::min(pmtiles::leaf_entries, file->entries.size() - i)));
    leaves.push_back({.first = file->entries[i].first, .offset = leaves.size(), .size = std::uint32_t(leaf.size()), .run = 0});
    co_await send(pmtiles::leaf_name(leaves.back().offset), std::move(leaf), "application/octet-stream", for_good);
  }
  if (!why.empty())
    co_return std::unexpected(why);
  const auto root = pmtiles::write_directory(leaves);
  auto header = file->header;
  header.root = {pmtiles::header_bytes, root.size()};
  header.metadata = {pmtiles::header_bytes + root.size(), file->metadata.size()};
  header.leaves = {0, leaves.size()};
  header.tiles = {0, objects.size()};
  auto manifest = joined({pmtiles::write_header(header, pmtiles::layout_t::objects), root, file->metadata});
  if (manifest.size() > pmtiles::start_bytes)
    co_return std::unexpected("there are too many tiles for one manifest");
  co_await send(pmtiles::manifest_name, std::move(manifest), "application/octet-stream", "public, max-age=300");
  if (!why.empty())
    co_return std::unexpected(why);
  co_return report;
}
} // namespace tessera::convert
