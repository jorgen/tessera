#pragma once

#include <cstdlib>
#include <expected>
#include <memory>
#include <print>
#include <string>
#include <utility>

#include <vio/event_loop.h>
#include <vio/task.h>
#include <vio/thread_pool.h>

#include <tessera/archive.h>
#include <tessera/source.h>
#include <tessera/survey.h>
#if defined(TESSERA_DEWFALL)
#include <tessera/dew_survey.h>
#endif

// The heights the examples show. The ground is that of terrain_tiles(), or of the URL in TESSERA_TERRAIN,
// with {z}, {x} and {y} in it; and a level world where that is "none". Before it goes TESSERA_HEIGHTS, a file
// of tessera_heights or where on the web one is, for the part of the world that it has.
struct ground_t
{
  std::unique_ptr<tessera::tile_source_t> world;
  std::unique_ptr<tessera::archive_t> country;
  std::unique_ptr<tessera::tile_source_t> both;

  [[nodiscard]] tessera::tile_source_t *source() const
  {
    return both ? both.get() : world.get();
  }
  // Whose they are.
  [[nodiscard]] std::string credit() const
  {
    return !world ? "" : !both || country->credit().empty() ? "Terrain Tiles" : "Terrain Tiles, " + country->credit();
  }
};

inline vio::task_t<ground_t> ground_from_environment(vio::event_loop_t &loop)
{
  ground_t out;
  auto from = tessera::terrain_tiles();
  if (const char *url = std::getenv("TESSERA_TERRAIN"))
    from.url = url;
  if (from.url == "none")
    co_return out;
  out.world = tessera::make_http_source(loop, std::move(from));
  if (const char *address = std::getenv("TESSERA_HEIGHTS"); address && *address)
  {
    auto country = co_await tessera::open_archive(loop, address);
    if (country)
    {
      out.country = std::move(*country);
      out.both = tessera::make_layered_source(*out.country, *out.world);
    }
    else
    {
      std::println(stderr, "the world's heights only: {}", country.error());
    }
  }
  co_return out;
}

// And where there is a scan, that goes before it, with buildings and trees: TESSERA_DEW names a point cloud that dewfall has converted, whose
// points are in metres of the UTM zone TESSERA_UTM, 32 without it. Null if none is named.
// TESSERA_DEW_CREDIT is what the viewer says of whose it is.
inline vio::task_t<std::expected<std::unique_ptr<tessera::survey_t>, std::string>> survey_from_environment(vio::event_loop_t &loop, vio::thread_pool_t &pool)
{
  const char *url = std::getenv("TESSERA_DEW");
  if (!url)
    co_return nullptr;
#if defined(TESSERA_DEWFALL)
  tessera::dew_survey_config_t config{.url = url};
  if (const char *zone = std::getenv("TESSERA_UTM"))
    config.utm_zone = std::atoi(zone);
  co_return co_await tessera::open_dew_survey(loop, pool, std::move(config));
#else
  (void)loop;
  (void)pool;
  co_return std::unexpected("TESSERA_DEW is set, and this was built without TESSERA_DEWFALL");
#endif
}
