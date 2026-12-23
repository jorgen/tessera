#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>

#include <vio/run.h>

#include "pmtiles.h"
#include "tessera/archive.h"

using namespace tessera;

TEST_CASE("pmtiles: a tile's number is its place along the curve")
{
  CHECK(pmtiles::number_of({0, 0, 0}) == 0);
  CHECK(pmtiles::number_of({1, 0, 0}) == 1);
  CHECK(pmtiles::number_of({1, 0, 1}) == 2);
  CHECK(pmtiles::number_of({1, 1, 1}) == 3);
  CHECK(pmtiles::number_of({1, 1, 0}) == 4);
  CHECK(pmtiles::number_of({2, 0, 0}) == 5);
  CHECK(pmtiles::number_of({12, 3423, 1763}) == 19078479); // of the format's own tests
}

TEST_CASE("pmtiles: a directory comes back as it was, and a broken one does not")
{
  const std::vector<pmtiles::entry_t> entries = {{5, 0, 100, 1}, {6, 100, 300, 3}, {40, 0, 100, 1}, {1000000, 70000, 20, 0}};
  auto bytes = pmtiles::write_directory(entries);
  const auto back = pmtiles::read_directory(bytes);
  REQUIRE(back);
  CHECK(*back == entries);
  CHECK(pmtiles::find(*back, 4) == nullptr);
  CHECK(pmtiles::find(*back, 8) == &(*back)[1]);
  CHECK(pmtiles::find(*back, 9) == nullptr);
  CHECK(pmtiles::find(*back, 5000000) == &(*back)[3]); // a leaf may have it
  bytes.resize(bytes.size() - 2);
  CHECK_FALSE(pmtiles::read_directory(bytes));
  CHECK_FALSE(pmtiles::read_directory({}));
}

namespace
{
std::vector<std::byte> text(std::string_view from)
{
  const auto *at = reinterpret_cast<const std::byte *>(from.data());
  return {at, at + from.size()};
}

// All zoom 3 of the world's west and one tile of zoom 4, with a leaf.
std::string write_archive()
{
  const auto path = (std::filesystem::temp_directory_path() / "tessera_test_archive.pmtiles").string();
  std::vector<pmtiles::entry_t> entries = {{pmtiles::number_of({3, 1, 1}), 0, 3, 1}, {pmtiles::number_of({4, 2, 2}), 3, 4, 1}};
  const auto leaf = pmtiles::write_directory(entries);
  const auto root = pmtiles::write_directory(std::vector<pmtiles::entry_t>{{entries.front().first, 0, std::uint32_t(leaf.size()), 0}});
  const auto json = text(R"({"name":"x","attribution":"\"Us\" & them"})");
  pmtiles::header_t header{.zoom_least = 3, .zoom_most = 4, .low = {60, -135}, .high = {80, -100}};
  header.root = {pmtiles::header_bytes, root.size()};
  header.metadata = {header.root.offset + root.size(), json.size()};
  header.leaves = {header.metadata.offset + json.size(), leaf.size()};
  header.tiles = {header.leaves.offset + leaf.size(), 7};
  std::ofstream out(path, std::ios::binary);
  for (const auto &part : {pmtiles::write_header(header), root, json, leaf, text("onefour")})
    out.write(reinterpret_cast<const char *>(part.data()), std::streamsize(part.size()));
  return path;
}

struct named_source_t final : tile_source_t
{
  [[nodiscard]] int zoom_most() const noexcept override
  {
    return 15;
  }
  vio::task_t<std::expected<std::vector<std::byte>, vio::error_t>> fetch(tile_id_t, vio::cancellation_t *) override
  {
    co_return text("world");
  }
};
} // namespace

TEST_CASE("archive: tiles out of one file, before those of the world")
{
  const auto path = write_archive();
  vio::run(
    [&](vio::event_loop_t &loop) -> vio::task_t<void>
    {
      const auto archive = co_await open_archive(loop, path);
      REQUIRE_MESSAGE(archive, archive.error());
      CHECK((*archive)->credit() == "\"Us\" & them");
      CHECK((*archive)->zoom_most() == 4);
      named_source_t world;
      const auto both = make_layered_source(**archive, world);
      CHECK(both->zoom_most() == 15);
      const auto is = [&](tile_id_t tile, std::string_view what) -> vio::task_t<void>
      {
        const auto got = co_await both->fetch(tile, nullptr);
        REQUIRE(got);
        CHECK(*got == text(what));
      };
      co_await is({3, 1, 1}, "one");
      co_await is({4, 2, 2}, "four");
      co_await is({4, 3, 3}, "world");
      co_await is({3, 6, 1}, "world");
      co_await is({5, 4, 4}, "world");
      const auto deepest = [&](tile_id_t tile, int zoom) -> vio::task_t<void>
      {
        const auto got = co_await both->zoom_most_at(tile, nullptr);
        REQUIRE(got);
        CHECK(*got == zoom);
      };
      co_await deepest({4, 2, 2}, 4);
      co_await deepest({9, 2 << 5, 2 << 5}, 4);
      co_await deepest({9, 3 << 5, 3 << 5}, 15);
      co_await deepest({9, 400, 60}, 15);

      const auto missing = co_await open_archive(loop, path + ".not");
      CHECK_FALSE(missing);
    });
  std::filesystem::remove(path);
}
