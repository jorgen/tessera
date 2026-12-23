#include "tessera/source.h"

#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <utility>

#if !defined(__EMSCRIPTEN__)
#include <vio/objstore/http_cache.h>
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
std::string default_cache_directory()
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
  return ((base.empty() ? std::filesystem::temp_directory_path() : std::filesystem::path(base)) / "tessera" / "tiles").string();
}

class http_source_t final : public tile_source_t
{
public:
  http_source_t(vio::event_loop_t &loop, http_source_config_t config)
    : _loop(loop)
    , _config(std::move(config))
    , _cache({.directory = _config.cache_directory.empty() ? default_cache_directory() : _config.cache_directory, .max_bytes = _config.cache_bytes})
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

    auto kept = _cache.lookup(request.url, "");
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
      if (auto body = _cache.note_not_modified(request.url, "", failed ? again : *response))
        co_return to_bytes(body->body);
    }
    if (!response)
      co_return std::unexpected(response.error());
    if (response->status == 200)
      _cache.store(request.url, "", *response, false);
    co_return tile_of(request, *response);
  }

private:
  vio::event_loop_t &_loop;
  http_source_config_t _config;
  vio::objstore::http_cache_t _cache;
  vio::http::connection_pool_t _connections;
};
#endif
} // namespace

std::unique_ptr<tile_source_t> make_http_source(vio::event_loop_t &loop, http_source_config_t config)
{
  return std::make_unique<http_source_t>(loop, std::move(config));
}
} // namespace tessera
