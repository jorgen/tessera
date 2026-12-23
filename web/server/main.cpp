#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <print>
#include <string>

#include <prism/prism.h>

#include <vio/event_loop.h>
#include <vio/run.h>
#include <vio/task.h>

namespace
{
std::string env_or(const char *name, std::string fallback)
{
  const char *value = std::getenv(name);
  return value ? std::string(value) : std::move(fallback);
}

std::uint16_t parse_port(const std::string &text, std::uint16_t fallback)
{
  std::uint16_t port = 0;
  const char *begin = text.data();
  return std::from_chars(begin, begin + text.size(), port).ec == std::errc{} && port != 0 ? port : fallback;
}
} // namespace

// tessera.limilind.com: the map runs in the browser and fetches its tiles itself, so this only hands out
// the files of the page, and /api/health for the deploy's check. The limilind-edge gateway in front of it
// does TLS and compression.
VIO_MAIN(loop, argc, argv)
{
  std::string site = env_or("TESSERA_SITE", "site");
  std::string host = env_or("TESSERA_HOST", "");
  std::uint16_t port = parse_port(env_or("TESSERA_PORT", "8080"), 8080);
  if (argc > 1)
    site = argv[1];
  if (argc > 2)
    port = parse_port(argv[2], port);

  std::println("tessera server on http://localhost:{} (site: {})", port, site);
  co_return co_await prism::run(loop, host, port,
                                [site](prism::app_t &app)
                                {
                                  app.get("/api/health", [](prism::request_t) -> vio::task_t<prism::response_t>
                                          { co_return prism::response_t::text(prism::status_t::ok, "ok\n"); });
                                  app.static_files("/", site, /*spa_fallback=*/false);
                                });
}
