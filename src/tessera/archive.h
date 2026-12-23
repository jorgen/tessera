#pragma once

#include <expected>
#include <memory>
#include <string>

#include <vio/event_loop.h>
#include <vio/task.h>

#include "tessera/source.h"

namespace tessera
{
// All the tiles of a map in one PMTiles file, read a piece at a time: so any place that keeps files and
// gives parts of them will do. tessera_heights makes such files of heights.
class archive_t : public tile_source_t
{
public:
  // Whose data it is, as the file says. Empty where it does not.
  [[nodiscard]] virtual const std::string &credit() const noexcept = 0;
};

// `address` is a file's path; https://...; or s3://bucket/name with a connection string of vio's after it, such
// as "s3://bucket/name?region=eu-north-1;anonymous=true". The loop outlives it.
[[nodiscard]] vio::task_t<std::expected<std::unique_ptr<archive_t>, std::string>> open_archive(vio::event_loop_t &loop, std::string address);
} // namespace tessera
