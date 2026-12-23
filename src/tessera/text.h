#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "tessera/gpu/gpu.h"

// Names as glyphs: HarfBuzz shapes, FreeType draws. It is vui's text engine (src/ui_text.cpp there)
// with one thing changed. An interface shows text at a few sizes, upright, and is best served by
// each glyph rasterized for its pixels; a map's names turn with their streets, change size with the
// zoom and need an outline to be read over anything. So the atlas holds distance fields, one for a
// glyph whatever its size.
namespace tessera
{
// A glyph from its text's start, in ems.
struct shaped_glyph_t
{
  // Its font, and this added where it is slanted: few fonts have an italic for every script, so it
  // is made from the upright.
  static constexpr std::uint16_t slanted = 0x8000;
  std::uint16_t font = 0;
  std::uint32_t glyph = 0;
  float x = 0; // its pen
  float y = 0; // down
  float advance = 0;
};

struct shaped_text_t
{
  std::vector<shaped_glyph_t> glyphs; // from left to right
  float width = 0;                    // ems
};

// Where a glyph is in the atlas, and its box from the pen in texels, y down.
struct atlas_glyph_t
{
  std::uint16_t x = 0;
  std::uint16_t y = 0;
  std::uint16_t width = 0; // 0 for one that shows nothing
  std::uint16_t height = 0;
  std::int16_t left = 0;
  std::int16_t top = 0;
};

class text_engine_t
{
public:
  // How many texels an em is, and how far outside an outline the field reaches.
  static constexpr int em_texels = 40;
  static constexpr int spread_texels = 8;
  static constexpr gpu::extent_t atlas_extent{2048, 2048};

  // With the system's fonts; an error when it has none where they are looked for.
  static std::expected<std::unique_ptr<text_engine_t>, std::string> create();
  ~text_engine_t();
  text_engine_t(const text_engine_t &) = delete;
  text_engine_t &operator=(const text_engine_t &) = delete;

  // Kept, so asking again for the same text is a lookup.
  const shaped_text_t &shape(std::string_view text, bool bold, bool italic = false);
  const atlas_glyph_t &glyph(std::uint16_t font, std::uint32_t glyph);

  // How many times the atlas filled up and was emptied: places taken from it before are wrong then.
  [[nodiscard]] std::uint32_t generation() const noexcept;
  // Send what is new in the atlas.
  std::expected<void, std::string> upload(gpu::device_t &device, gpu::texture_t texture);

private:
  text_engine_t();
  struct impl_t;
  std::unique_ptr<impl_t> _impl;
};
} // namespace tessera
