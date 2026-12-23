#pragma once

#include <expected>
#include <memory>
#include <string>

#include <vio/event_loop.h>
#include <vio/task.h>

#include "tessera/source.h"

namespace tessera
{
// All the tiles of a map in one place, with an index of which there are. On a disk that is one PMTiles file;
// where objects are kept it is one for each tile, which is what those are good at. tessera_heights makes both.
class archive_t : public tile_source_t
{
public:
  // Whose data it is, as the file says. Empty where it does not.
  [[nodiscard]] virtual const std::string &credit() const noexcept = 0;
};

// `address` is a path; https://...; or s3://bucket/name with a connection string of vio's after it, such as
// "s3://bucket/name?region=eu-north-1;anonymous=true". One that ends with .pmtiles is a file, of which parts are
// read; any other is a folder of objects, which are read whole. The loop outlives it.
[[nodiscard]] vio::task_t<std::expected<std::unique_ptr<archive_t>, std::string>> open_archive(vio::event_loop_t &loop, std::string address);
} // namespace tessera
