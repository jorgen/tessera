#include <doctest/doctest.h>

#include <span>
#include <vector>

#include "carry.h"
#include "tile_writer.h"

using namespace tessera;

namespace
{
template <typename T>
std::vector<std::byte> bytes_of(const T &value)
{
  carry::writer_t writer;
  writer(value);
  return std::move(writer.bytes);
}

template <typename T>
bool read(std::span<const std::byte> bytes, T &out)
{
  carry::reader_t reader(bytes);
  reader(out);
  return reader.finished();
}
} // namespace

// That no field is forgotten is seen to where it is written: one more does not compile.
TEST_CASE("carry: a style arrives as it was sent, and a tile is cut up the same with it")
{
  writer::layer_t streets{.name = "streets"};
  streets.add(2, {{{100, 100}, {4000, 3000}}}, {{"kind", writer::layer_t::text("motorway")}});
  writer::layer_t names{.name = "place_labels"};
  names.add(1, {{{2000, 2000}}}, {{"kind", writer::layer_t::text("city")}, {"name", writer::layer_t::text("Oslo")}});
  writer::bytes_t tile;
  streets.write(tile);
  names.write(tile);

  for (const auto &named : styles())
  {
    CAPTURE(named.name);
    const auto style = named.make();
    const auto sent = bytes_of(style);
    style_t come;
    REQUIRE(read(sent, come));
    CHECK(bytes_of(come) == sent);
    CHECK(come.background == style.background);
    CHECK(come.layers.size() == style.layers.size());
    CHECK(come.layers.back().width == style.layers.back().width);
    CHECK(come.labels.back().priority == style.labels.back().priority);
    CHECK(same_tiles(come, style));

    const auto here = build_tile(tile, style);
    const auto there = build_tile(tile, come);
    REQUIRE(here);
    REQUIRE(there);
    CHECK_FALSE(here->segments.empty());
    CHECK(here->labels.size() == 1);
    const auto mesh = bytes_of(*there);
    CHECK(bytes_of(*here) == mesh);
    tile_mesh_t back;
    REQUIRE(read(mesh, back));
    CHECK(back.labels.front().text == "Oslo");
    CHECK(bytes_of(back) == mesh);
  }
}

TEST_CASE("carry: what is cut short or too long is refused")
{
  const auto sent = bytes_of(shortbread_light());
  for (std::size_t size = 0; size < sent.size(); size += 7)
  {
    style_t come;
    CHECK_FALSE(read(std::span(sent).first(size), come));
  }
  auto longer = sent;
  longer.push_back({});
  style_t come;
  CHECK_FALSE(read(longer, come));
}
