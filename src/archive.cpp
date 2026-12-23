#include "tessera/archive.h"

#include <algorithm>
#include <coroutine>
#include <format>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <vio/objstore/create_object_store.h>
#include <vio/objstore/http_object_store.h>

#include "pmtiles.h"

namespace tessera
{
namespace
{
using store_t = vio::objstore::io_manager_t;

// Files that anybody may have, by their address.
class web_store_t final : public vio::objstore::http_io_manager_t
{
public:
  web_store_t(vio::event_loop_t &loop, std::string folder)
    : http_io_manager_t(loop)
    , _folder(std::move(folder))
  {
  }

protected:
  vio::http::request_t build_request(const std::string &method, const std::string &name, std::span<const std::uint8_t>, const vio::objstore::io_range_t *range) const override
  {
    vio::http::request_t out;
    out.method = method;
    out.url = _folder + "/" + name;
    out.max_redirects = 3;
    if (range && range->size >= 0)
      out.headers.push_back({"Range", std::format("bytes={}-{}", range->offset, range->offset + range->size - 1)});
    return out;
  }

private:
  std::string _folder;
};

struct place_t
{
  std::unique_ptr<store_t> store;
  std::string name; // of the file; with a folder of objects it has none
  pmtiles::layout_t layout = pmtiles::layout_t::file;
};

std::expected<place_t, std::string> place_of(vio::event_loop_t &loop, std::string address)
{
  std::string how;
  const bool cloud = address.starts_with("s3://");
  if (cloud)
  {
    if (const auto at = address.find('?'); at != std::string::npos)
    {
      how = address.substr(at + 1);
      address.resize(at);
    }
  }
#if defined(_WIN32)
  if (!address.contains("://"))
    std::ranges::replace(address, '\\', '/');
#endif
  place_t out;
  std::string folder = address;
  if (address.ends_with(".pmtiles"))
  {
    const auto slash = address.rfind('/');
    folder = slash == std::string::npos ? "." : address.substr(0, slash);
    out.name = address.substr(slash == std::string::npos ? 0 : slash + 1);
  }
  else
  {
    out.layout = pmtiles::layout_t::objects;
    while (folder.ends_with('/'))
      folder.pop_back();
  }
#if defined(__EMSCRIPTEN__)
  const bool web = !cloud; // there are no files, and an address may go from the page's own
#else
  const bool web = address.starts_with("https://");
#endif
  if (web)
  {
    out.store = std::make_unique<web_store_t>(loop, std::move(folder));
    return out;
  }
  const auto options = vio::objstore::parse_connection_string(how);
  if (!options)
    return std::unexpected(options.error().msg);
  auto store = vio::objstore::create_io_manager(cloud ? folder : "dir://" + folder, *options, loop);
  if (!store)
    return std::unexpected(store.error().msg);
  out.store = std::move(*store);
  return out;
}

using bytes_t = std::expected<std::vector<std::byte>, vio::error_t>;

vio::task_t<bytes_t> read(store_t &store, std::string name, pmtiles::part_t part, bool all = true)
{
  std::vector<std::byte> out(part.size);
  const auto got = co_await store.read_object(std::move(name), reinterpret_cast<std::uint8_t *>(out.data()), {std::int64_t(part.offset), std::int64_t(part.size)});
  if (!got)
    co_return std::unexpected(got.error());
  if (all && *got != part.size)
    co_return std::unexpected(vio::error_t{.code = -1, .msg = "a file of tiles that ends too soon"});
  out.resize(*got);
  co_return out;
}

// An object of that size.
vio::task_t<bytes_t> read_whole(store_t &store, std::string name, std::size_t size, bool all = true)
{
  std::vector<std::byte> out(size);
  const auto got = co_await store.read_object_all(std::move(name), reinterpret_cast<std::uint8_t *>(out.data()), out.size());
  if (!got)
    co_return std::unexpected(got.error());
  if (all && *got != size)
    co_return std::unexpected(vio::error_t{.code = -1, .msg = "an object of tiles that is not as large as it was"});
  out.resize(*got);
  co_return out;
}

// The text after "attribution": in the JSON, as this program's tools write it.
std::string credit_in(std::string_view json)
{
  const std::string_view key = "\"attribution\"";
  auto at = json.find(key);
  if (at == std::string_view::npos)
    return {};
  at = json.find('"', at + key.size());
  std::string out;
  for (++at; at != 0 && at < json.size() && json[at] != '"'; ++at)
  {
    if (json[at] == '\\' && at + 1 < json.size())
      ++at;
    out += json[at];
  }
  return out;
}

class archive_source_t final : public archive_t
{
public:
  archive_source_t(place_t place, pmtiles::header_t header, std::vector<pmtiles::entry_t> root, std::string credit)
    : _place(std::move(place))
    , _header(header)
    , _root(std::move(root))
    , _credit(std::move(credit))
    , _low(to_world({header.high.lat, header.low.lon}))
    , _high(to_world({header.low.lat, header.high.lon}))
  {
  }

  [[nodiscard]] const std::string &credit() const noexcept override
  {
    return _credit;
  }

  [[nodiscard]] int zoom_most() const noexcept override
  {
    return _header.zoom_most;
  }

  vio::task_t<std::expected<int, vio::error_t>> zoom_most_at(tile_id_t tile, vio::cancellation_t *) override
  {
    if (tile.z > _header.zoom_most)
      tile = tile.ancestor(tile.z - _header.zoom_most);
    const auto found = co_await find(tile);
    if (!found)
      co_return std::unexpected(found.error());
    co_return found->size > 0 ? int(_header.zoom_most) : -1;
  }

  vio::task_t<bytes_t> fetch(tile_id_t tile, vio::cancellation_t *cancel) override
  {
    const auto found = co_await find(tile);
    if (!found)
      co_return std::unexpected(found.error());
    if (found->size == 0)
      co_return std::vector<std::byte>{};
    if (cancel && cancel->is_cancelled())
      co_return std::unexpected(vio::error_t{.code = -1, .msg = "no longer wanted"});
    if (_place.layout == pmtiles::layout_t::objects)
      co_return co_await read_whole(*_place.store, pmtiles::tile_name(found->offset), found->size);
    co_return co_await read(*_place.store, _place.name, {_header.tiles.offset + found->offset, found->size});
  }

private:
  struct leaf_t
  {
    std::vector<pmtiles::entry_t> entries;
    bool here = false;
    std::string why; // it will not be
    std::vector<std::coroutine_handle<>> waiting;
  };
  struct suspended_t
  {
    leaf_t &leaf;
    [[nodiscard]] bool await_ready() const noexcept
    {
      return false;
    }
    void await_suspend(std::coroutine_handle<> handle) const
    {
      leaf.waiting.push_back(handle);
    }
    void await_resume() const noexcept
    {
    }
  };

  // Nothing of size 0 where there is no such tile.
  vio::task_t<std::expected<pmtiles::part_t, vio::error_t>> find(tile_id_t tile)
  {
    const double size = 1.0 / double(1u << tile.z);
    const bool within = tile.z >= _header.zoom_least && tile.z <= _header.zoom_most && tile.x * size <= _high.x && (tile.x + 1) * size >= _low.x && tile.y * size <= _high.y && (tile.y + 1) * size >= _low.y;
    if (!within)
      co_return pmtiles::part_t{};
    const auto number = pmtiles::number_of(tile);
    const auto *entry = pmtiles::find(_root, number);
    std::shared_ptr<leaf_t> leaf;
    // The format allows leaves of leaves; nobody makes more than one of those.
    for (int depth = 0; entry && entry->run == 0 && depth < 3; ++depth)
    {
      leaf = co_await leaf_at({entry->offset, entry->size});
      if (!leaf->here)
        co_return std::unexpected(vio::error_t{.code = -1, .msg = leaf->why});
      entry = pmtiles::find(leaf->entries, number);
    }
    if (!entry || entry->run == 0)
      co_return pmtiles::part_t{};
    co_return pmtiles::part_t{entry->offset, entry->size};
  }

  // Each is read once, however many ask, and kept: all of a country's are a megabyte.
  vio::task_t<std::shared_ptr<leaf_t>> leaf_at(pmtiles::part_t part)
  {
    auto &found = _leaves[part.offset];
    if (found)
    {
      const auto leaf = found;
      if (!leaf->here)
        co_await suspended_t{*leaf};
      co_return leaf;
    }
    const auto leaf = found = std::make_shared<leaf_t>();
    bytes_t bytes;
    if (_place.layout == pmtiles::layout_t::objects)
      bytes = co_await read_whole(*_place.store, pmtiles::leaf_name(part.offset), part.size);
    else
      bytes = co_await read(*_place.store, _place.name, {_header.leaves.offset + part.offset, part.size});
    if (!bytes)
    {
      leaf->why = bytes.error().msg;
    }
    else if (auto entries = pmtiles::read_directory(*bytes); !entries)
    {
      leaf->why = entries.error();
    }
    else
    {
      leaf->entries = std::move(*entries);
      leaf->here = true;
    }
    if (!leaf->here)
      _leaves.erase(part.offset); // the next to want it asks again
    for (const auto handle : std::exchange(leaf->waiting, {}))
      handle.resume();
    co_return leaf;
  }

  place_t _place;
  pmtiles::header_t _header;
  std::vector<pmtiles::entry_t> _root;
  std::string _credit;
  world_t _low;
  world_t _high;
  std::unordered_map<std::uint64_t, std::shared_ptr<leaf_t>> _leaves;
};
} // namespace

vio::task_t<std::expected<std::unique_ptr<archive_t>, std::string>> open_archive(vio::event_loop_t &loop, std::string address)
{
  auto place = place_of(loop, address);
  if (!place)
    co_return std::unexpected(std::format("{}: {}", address, place.error()));
  bytes_t start;
  if (place->layout == pmtiles::layout_t::objects)
    start = co_await read_whole(*place->store, pmtiles::manifest_name, pmtiles::start_bytes, false);
  else
    start = co_await read(*place->store, place->name, {0, pmtiles::start_bytes}, false);
  if (!start)
    co_return std::unexpected(std::format("{}: {}", address, start.error().msg));
  const auto header = pmtiles::read_header(*start, place->layout);
  if (!header)
    co_return std::unexpected(std::format("{}: {}", address, header.error()));
  if (header->root.offset + header->root.size > start->size())
    co_return std::unexpected(std::format("{}: it ends too soon", address));
  auto root = pmtiles::read_directory(std::span(*start).subspan(header->root.offset, header->root.size));
  if (!root)
    co_return std::unexpected(std::format("{}: {}", address, root.error()));
  std::string credit;
  if (header->metadata.size > 0 && header->metadata.size < (1u << 20))
  {
    // Ours has it at the start too.
    const auto &part = header->metadata;
    bytes_t text;
    if (part.offset < start->size() && part.size <= start->size() - part.offset)
      text = std::vector(start->begin() + std::ptrdiff_t(part.offset), start->begin() + std::ptrdiff_t(part.offset + part.size));
    else if (place->layout == pmtiles::layout_t::file)
      text = co_await read(*place->store, place->name, part);
    if (text)
      credit = credit_in({reinterpret_cast<const char *>(text->data()), text->size()});
  }
  co_return std::make_unique<archive_source_t>(std::move(*place), *header, std::move(*root), std::move(credit));
}
} // namespace tessera
