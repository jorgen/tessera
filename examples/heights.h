#pragma once

#include <cstdlib>
#include <expected>
#include <memory>
#include <string>

#include <vio/event_loop.h>
#include <vio/task.h>
#include <vio/thread_pool.h>

#include <tessera/survey.h>
#if defined(TESSERA_DEWFALL)
#include <tessera/dew_survey.h>
#endif

// The heights the examples show: TESSERA_DEW names a point cloud that dewfall has converted, whose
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
