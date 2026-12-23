#include <doctest/doctest.h>

#include <filesystem>

#include <vio/objstore/http_cache.h>
#include <vio/run.h>

#include "tessera/source.h"

using namespace tessera;

TEST_CASE("source: a tile that is kept is not asked for")
{
  const auto directory = (std::filesystem::temp_directory_path() / "tessera_test_source").string();
  std::filesystem::remove_all(directory);
  {
    vio::objstore::http_cache_t cache({.directory = directory, .max_bytes = 1 << 20});
    vio::http::response_t response;
    response.status = 200;
    response.body = "a tile";
    cache.store("http://127.0.0.1:1/3/2/1", "", response, true);
  }
  vio::run(
    [&](vio::event_loop_t &loop) -> vio::task_t<void>
    {
      const auto source = make_http_source(loop, {.url = "http://127.0.0.1:1/{z}/{x}/{y}", .cache_directory = directory});
      const auto tile = co_await source->fetch({3, 2, 1}, nullptr);
      REQUIRE(tile);
      CHECK(tile->size() == 6);
      CHECK(tile->front() == std::byte('a'));
    });
  std::filesystem::remove_all(directory);
}
