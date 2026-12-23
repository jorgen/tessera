#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>

#include <vio/event_loop.h>
#include <vio/task.h>

namespace tessera::convert
{
struct copy_config_t
{
  std::filesystem::path from; // a PMTiles file
  // A folder, or s3://bucket/name with a connection string after a ?. There may be no tiles there yet: objects
  // that somebody has read are never changed, so other tiles go to another place.
  std::string to;
  int at_once = 32;
  // Leave out what an earlier copy of the same file got to send before it was stopped.
  bool resume = false;
  std::function<void(const std::string &)> say;
};

struct copy_report_t
{
  std::uint64_t objects = 0;
  std::uint64_t left_out = 0; // they were there
  std::uint64_t bytes = 0;
};

// The tiles of one file as an object each, for open_archive(). The manifest comes last: until then nobody
// finds anything.
[[nodiscard]] vio::task_t<std::expected<copy_report_t, std::string>> copy_to_objects(vio::event_loop_t &loop, copy_config_t config);
} // namespace tessera::convert
