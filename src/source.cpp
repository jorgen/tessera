#include "tessera/source.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#if !defined(__EMSCRIPTEN__)
#include <vio/objstore/http_cache.h>
#include <vio/operation/work.h>
#include <vio/thread_pool.h>
#endif
#include <vio/operation/http_client.h>

namespace tessera
{
namespace
{
void replace(std::string &text, std::string_view what, const std::string &with)
{
  if (const auto at = text.find(what); at != std::string::npos)
    text.replace(at, what.size(), with);
}

vio::http::request_t request_of(const http_source_config_t &config, tile_id_t id)
{
  vio::http::request_t request;
  request.url = config.url;
  replace(request.url, "{z}", std::to_string(id.z));
  replace(request.url, "{x}", std::to_string(id.x));
  replace(request.url, "{y}", std::to_string(id.y));
  request.max_redirects = 3;
  if (!config.application.empty())
    request.headers.push_back({"X-Requested-With", config.application});
  return request;
}

std::vector<std::byte> to_bytes(const std::string &body)
{
  const auto *data = reinterpret_cast<const std::byte *>(body.data());
  return {data, data + body.size()};
}

// A tile from an answer that is not an older one's: empty where the server has none.
std::expected<std::vector<std::byte>, vio::error_t> tile_of(const vio::http::request_t &request, const vio::http::response_t &response)
{
  if (response.status == 404 || response.status == 204)
    return std::vector<std::byte>{};
  if (response.status != 200)
    return std::unexpected(vio::error_t{.code = -1, .msg = request.url + " answered " + std::to_string(response.status)});
  return to_bytes(response.body);
}

class layered_source_t final : public tile_source_t
{
public:
  layered_source_t(tile_source_t &over, tile_source_t &under)
    : _over(over)
    , _under(under)
  {
  }

  [[nodiscard]] int zoom_most() const noexcept override
  {
    return std::max(_over.zoom_most(), _under.zoom_most());
  }

  vio::task_t<std::expected<int, vio::error_t>> zoom_most_at(tile_id_t tile, vio::cancellation_t *cancel) override
  {
    auto zoom = co_await _over.zoom_most_at(tile, cancel);
    if (zoom && *zoom < 0)
      zoom = co_await _under.zoom_most_at(tile, cancel);
    co_return zoom;
  }

  vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t id, vio::cancellation_t *cancel) override
  {
    auto tile = co_await _over.fetch(id, cancel);
    if (tile && tile->empty())
      tile = co_await _under.fetch(id, cancel);
    co_return tile;
  }

private:
  tile_source_t &_over;
  tile_source_t &_under;
};

#if defined(__EMSCRIPTEN__)
// The browser keeps what it fetches, as the server allows, so there is nothing to keep here.
class http_source_t final : public tile_source_t
{
public:
  http_source_t(vio::event_loop_t &loop, http_source_config_t config)
    : _loop(loop)
    , _config(std::move(config))
  {
  }

  [[nodiscard]] int zoom_most() const noexcept override
  {
    return _config.zoom_most;
  }

  vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t id, vio::cancellation_t *cancel) override
  {
    const auto request = request_of(_config, id);
    auto response = co_await vio::http::fetch(_loop, request, cancel);
    if (!response)
      co_return std::unexpected(response.error());
    co_return tile_of(request, *response);
  }

private:
  vio::event_loop_t &_loop;
  http_source_config_t _config;
};
#else
std::string default_cache_directory(const char *name)
{
  const auto variable = [](const char *name) -> std::string
  {
    const char *value = std::getenv(name);
    return value ? value : "";
  };
#if defined(_WIN32)
  const std::string base = variable("LOCALAPPDATA");
#elif defined(__APPLE__)
  const std::string home = variable("HOME");
  const std::string base = home.empty() ? "" : home + "/Library/Caches";
#else
  const std::string home = variable("HOME");
  const std::string xdg = variable("XDG_CACHE_HOME");
  const std::string base = !xdg.empty() ? xdg : home.empty() ? "" : home + "/.cache";
#endif
  return ((base.empty() ? std::filesystem::temp_directory_path() : std::filesystem::path(base)) / "tessera" / name).string();
}

class http_source_t final : public tile_source_t
{
public:
  http_source_t(vio::event_loop_t &loop, http_source_config_t config)
    : _loop(loop)
    , _config(std::move(config))
    , _cache({.directory = _config.cache_directory.empty() ? default_cache_directory("tiles") : _config.cache_directory, .max_bytes = _config.cache_bytes})
  {
  }

  [[nodiscard]] int zoom_most() const noexcept override
  {
    return _config.zoom_most;
  }

  vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t id, vio::cancellation_t *cancel) override
  {
    using state_t = vio::objstore::http_cache_t::state_t;
    auto request = request_of(_config, id);

    std::function look = [this, url = request.url] { return _cache.lookup(url, ""); };
    auto kept = co_await on_disk(std::move(look));
    if (kept.state == state_t::fresh)
      co_return to_bytes(kept.response.body);
    if (kept.state == state_t::stale)
    {
      if (!kept.etag.empty())
        request.headers.push_back({"If-None-Match", kept.etag});
      if (!kept.last_modified.empty())
        request.headers.push_back({"If-Modified-Since", kept.last_modified});
    }
    auto response = co_await vio::http::fetch(_loop, request, cancel, &_connections);
    const bool failed = !response || response->status >= 500;
    if (kept.state == state_t::stale && (failed || response->status == 304) && !(cancel && cancel->is_cancelled()))
    {
      // Unchanged; or the server cannot be asked, and an old map is better than none. That one is
      // asked about again in a minute.
      vio::http::response_t again;
      if (failed)
        again.headers.push_back({"Cache-Control", "max-age=60"});
      std::function note = [this, url = request.url, answer = failed ? again : *response] { return _cache.note_not_modified(url, "", answer); };
      if (const auto body = co_await on_disk(std::move(note)))
        co_return to_bytes(body->body);
    }
    if (!response)
      co_return std::unexpected(response.error());
    auto tile = tile_of(request, *response);
    if (response->status == 200)
      _disk.enqueue_detached([this, url = request.url, response = std::move(*response)] { _cache.store(url, "", response, false); });
    co_return tile;
  }

private:
  // The cache reads and writes whole files, 1 ms for a small tile and 6 for a large one, and a view may
  // ask for six at once: that is a frame late if it is done on the loop.
  template <typename T>
  vio::task_t<T> on_disk(std::function<T()> work)
  {
    std::vector<std::function<std::expected<T, vio::error_t>()>> items;
    items.emplace_back(std::move(work));
    auto done = co_await vio::schedule_work<T>(_loop, _disk, std::move(items));
    co_return std::move(*done.front());
  }

  vio::event_loop_t &_loop;
  http_source_config_t _config;
  vio::objstore::http_cache_t _cache;
  vio::http::connection_pool_t _connections;
  vio::thread_pool_t _disk{1}; // one, as the cache does one thing at a time; last, so that it ends first
};
#endif
} // namespace

vio::task_t<std::expected<int, vio::error_t>> tile_source_t::zoom_most_at(tile_id_t, vio::cancellation_t *)
{
  co_return zoom_most();
}

std::unique_ptr<tile_source_t> make_layered_source(tile_source_t &over, tile_source_t &under)
{
  return std::make_unique<layered_source_t>(over, under);
}

http_source_config_t terrain_tiles()
{
  http_source_config_t out{.url = "https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png", .zoom_most = 15};
#if !defined(__EMSCRIPTEN__)
  out.cache_directory = default_cache_directory("terrain");
#endif
  return out;
}

std::unique_ptr<tile_source_t> make_http_source(vio::event_loop_t &loop, http_source_config_t config)
{
  return std::make_unique<http_source_t>(loop, std::move(config));
}
} // namespace tessera
