#include "tessera/text.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_map>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include <hb.h>

#include "distance_field.h"

namespace tessera
{
namespace
{
// Where fonts are, as vui has it (G40, G77 there): lists of what systems come with, not a query.
struct font_paths_t
{
  std::vector<std::string> regular;
  std::vector<std::string> bold;
  std::vector<std::string> fallback;
};

font_paths_t font_paths()
{
  font_paths_t out;
#if defined(_WIN32)
  const char *windir = std::getenv("WINDIR");
  const std::string fonts = std::string(windir ? windir : "C:\\Windows") + "\\Fonts\\";
  out.regular = {fonts + "segoeui.ttf", fonts + "arial.ttf"};
  out.bold = {fonts + "seguisb.ttf", fonts + "segoeuib.ttf", fonts + "arialbd.ttf"};
  for (const char *name :
       {"seguisym.ttf", "msyh.ttc", "YuGothR.ttc", "msgothic.ttc", "malgun.ttf", "simsun.ttc", "Nirmala.ttc", "Nirmala.ttf", "LeelawUI.ttf", "ebrima.ttf", "gadugi.ttf", "mmrtext.ttf", "mvboli.ttf", "monbaiti.ttf", "himalaya.ttf", "arial.ttf"})
    out.fallback.push_back(fonts + name);
#elif defined(__APPLE__)
  out.regular = {"/System/Library/Fonts/SFNS.ttf", "/System/Library/Fonts/Helvetica.ttc", "/System/Library/Fonts/Geneva.ttf"};
  out.bold = {"/System/Library/Fonts/Supplemental/Arial Bold.ttf"};
  out.fallback = {"/System/Library/Fonts/Supplemental/Arial Unicode.ttf", "/Library/Fonts/Arial Unicode.ttf",           "/System/Library/Fonts/PingFang.ttc",
                  "/System/Library/Fonts/Hiragino Sans GB.ttc",           "/System/Library/Fonts/AppleSDGothicNeo.ttc", "/System/Library/Fonts/Geneva.ttf"};
#else
  const char *dirs[] = {"/usr/share/fonts/truetype/dejavu/", "/usr/share/fonts/TTF/",
                        "/usr/share/fonts/truetype/noto/",   "/usr/share/fonts/noto/",
                        "/usr/share/fonts/google-noto/",     "/usr/share/fonts/opentype/noto/",
                        "/usr/share/fonts/noto-cjk/",        "/usr/share/fonts/truetype/liberation/",
                        "/usr/share/fonts/liberation-sans/", "/usr/share/fonts/"};
  const auto everywhere = [&](std::vector<std::string> &list, std::initializer_list<const char *> names)
  {
    for (const char *name : names)
    {
      for (const char *dir : dirs)
        list.push_back(std::string(dir) + name);
    }
  };
  everywhere(out.regular, {"NotoSans-Regular.ttf", "DejaVuSans.ttf", "LiberationSans-Regular.ttf"});
  everywhere(out.bold, {"NotoSans-Bold.ttf", "DejaVuSans-Bold.ttf", "LiberationSans-Bold.ttf"});
  everywhere(out.fallback, {"DejaVuSans.ttf", "NotoSansCJK-Regular.ttc", "NotoSansArabic-Regular.ttf", "NotoSansHebrew-Regular.ttf", "NotoSansDevanagari-Regular.ttf", "NotoSansThai-Regular.ttf"});
#endif
  return out;
}

struct font_t
{
  std::vector<char> bytes; // both faces read from it
  FT_Face face = nullptr;
  hb_font_t *shaper = nullptr;

  font_t() = default;
  font_t(const font_t &) = delete;
  font_t &operator=(const font_t &) = delete;
  ~font_t()
  {
    if (shaper)
      hb_font_destroy(shaper);
    if (face)
      FT_Done_Face(face);
  }
};

// Glyph positions come back from HarfBuzz in this many to the em.
constexpr int shaper_units = 1 << 16;

std::unique_ptr<font_t> load(FT_Library library, const std::string &path)
{
  std::ifstream file(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary | std::ios::ate);
  if (!file)
    return nullptr;
  auto font = std::make_unique<font_t>();
  const auto size = std::streamoff(file.tellg());
  if (size <= 0)
    return nullptr;
  font->bytes.resize(std::size_t(size));
  file.seekg(0);
  if (!file.read(font->bytes.data(), size))
    return nullptr;
  if (FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte *>(font->bytes.data()), FT_Long(size), 0, &font->face) != 0)
    return nullptr;
  if (!FT_IS_SCALABLE(font->face) || FT_Set_Pixel_Sizes(font->face, 0, text_engine_t::em_texels) != 0)
    return nullptr;
  hb_blob_t *blob = hb_blob_create(font->bytes.data(), unsigned(size), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  hb_face_t *face = hb_face_create(blob, 0);
  font->shaper = hb_font_create(face);
  hb_font_set_scale(font->shaper, shaper_units, shaper_units);
  hb_face_destroy(face);
  hb_blob_destroy(blob);
  return font;
}

// The code point at `i` of UTF-8 `text`, stepping past it; U+FFFD for a malformed byte.
char32_t next_code_point(std::string_view text, std::size_t &i) noexcept
{
  const auto lead = std::uint8_t(text[i]);
  const int length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xe ? 3 : (lead >> 3) == 0x1e ? 4 : 0;
  if (length == 0 || i + std::size_t(length) > text.size())
  {
    ++i;
    return 0xfffd;
  }
  char32_t code = length == 1 ? lead : char32_t(lead & (0x7f >> length));
  for (int k = 1; k < length; ++k)
  {
    const auto next = std::uint8_t(text[i + std::size_t(k)]);
    if ((next & 0xc0) != 0x80)
    {
      ++i;
      return 0xfffd;
    }
    code = (code << 6) | (next & 0x3f);
  }
  i += std::size_t(length);
  return code;
}
} // namespace

struct text_engine_t::impl_t
{
  // Finds a string by a view of it, without making one.
  struct hash_t
  {
    using is_transparent = void;
    std::size_t operator()(std::string_view text) const noexcept
    {
      return std::hash<std::string_view>()(text);
    }
  };

  FT_Library library = nullptr;
  // 0 is the regular font and 1 the bold one, then the fallbacks: loaded when first needed, as one
  // for Chinese is tens of megabytes.
  std::vector<std::unique_ptr<font_t>> fonts;
  std::vector<std::string> paths;
  std::vector<bool> tried;
  std::unordered_map<char32_t, std::uint16_t> font_of; // for what neither of the first two has
  // Regular and bold, then both of them slanted.
  std::unordered_map<std::string, shaped_text_t, hash_t, std::equal_to<>> shaped[4];

  std::unordered_map<std::uint64_t, atlas_glyph_t> glyphs;
  std::vector<std::uint8_t> pixels;
  int shelf_x = 0;
  int shelf_y = 0;
  int shelf_height = 0;
  int dirty_top = atlas_extent.height;
  int dirty_bottom = 0;
  std::uint32_t generation = 0;

  ~impl_t()
  {
    fonts.clear();
    if (library)
      FT_Done_FreeType(library);
  }

  font_t *font(std::size_t index)
  {
    if (!tried[index])
    {
      tried[index] = true;
      fonts[index] = load(library, paths[index]);
    }
    return fonts[index].get();
  }

  std::uint16_t font_for(char32_t code, std::uint16_t first)
  {
    const auto has = [&](std::size_t index)
    {
      const auto *candidate = font(index);
      return candidate && FT_Get_Char_Index(candidate->face, code) != 0;
    };
    if (has(first))
      return first;
    if (const auto it = font_of.find(code); it != font_of.end())
      return it->second;
    std::uint16_t found = first;
    for (std::size_t i = 2; i < fonts.size() && found == first; ++i)
    {
      if (has(i))
        found = std::uint16_t(i);
    }
    font_of.emplace(code, found);
    return found;
  }

  void shape_run(std::string_view text, std::size_t from, std::size_t to, std::uint16_t index, hb_direction_t direction, shaped_text_t &out)
  {
    auto *with = font(index);
    if (!with)
      return;
    hb_buffer_t *buffer = hb_buffer_create();
    hb_buffer_add_utf8(buffer, text.data(), int(text.size()), unsigned(from), int(to - from));
    hb_buffer_guess_segment_properties(buffer);
    if (hb_buffer_get_script(buffer) == HB_SCRIPT_COMMON || hb_buffer_get_script(buffer) == HB_SCRIPT_INVALID)
      hb_buffer_set_direction(buffer, direction);
    hb_shape(with->shaper, buffer, nullptr, 0);
    unsigned count = 0;
    const auto *infos = hb_buffer_get_glyph_infos(buffer, &count);
    const auto *positions = hb_buffer_get_glyph_positions(buffer, &count);
    constexpr float scale = 1.0f / shaper_units;
    for (unsigned i = 0; i < count; ++i)
    {
      const float advance = float(positions[i].x_advance) * scale;
      out.glyphs.push_back({index, infos[i].codepoint, out.width + float(positions[i].x_offset) * scale, -float(positions[i].y_offset) * scale, advance});
      out.width += advance;
    }
    hb_buffer_destroy(buffer);
  }

  shaped_text_t shape(const std::string &text, bool bold)
  {
    struct run_t
    {
      std::size_t from;
      std::size_t to;
      std::uint16_t font;
    };
    std::vector<run_t> runs;
    const std::uint16_t first = bold && font(1) ? 1 : 0;
    auto *unicode = hb_unicode_funcs_get_default();
    std::optional<hb_direction_t> direction;
    for (std::size_t i = 0; i < text.size();)
    {
      const std::size_t from = i;
      const char32_t code = next_code_point(text, i);
      const auto script = hb_unicode_script(unicode, code);
      const bool plain = script == HB_SCRIPT_COMMON || script == HB_SCRIPT_INHERITED;
      if (!plain && !direction)
        direction = hb_script_get_horizontal_direction(script);
      // Spaces and marks stay with what they are beside, where that font has them.
      std::uint16_t use = first;
      if (plain && !runs.empty() && font(runs.back().font) && FT_Get_Char_Index(font(runs.back().font)->face, code) != 0)
        use = runs.back().font;
      else
        use = font_for(code, first);
      // A name in letters no font here has would be a row of boxes, which says less than nothing.
      if (!plain && (!font(use) || FT_Get_Char_Index(font(use)->face, code) == 0))
        return {};
      if (!runs.empty() && runs.back().font == use)
        runs.back().to = i;
      else
        runs.push_back({from, i, use});
    }
    // Not the whole of Unicode's bidirectional algorithm: a name is nearly always in one script, and
    // this has its runs in the right order when it is not.
    const auto way = direction.value_or(HB_DIRECTION_LTR);
    if (way == HB_DIRECTION_RTL)
      std::ranges::reverse(runs);
    shaped_text_t out;
    for (const auto &run : runs)
      shape_run(text, run.from, run.to, run.font, way, out);
    return out;
  }

  atlas_glyph_t draw(std::uint16_t index, std::uint32_t glyph)
  {
    auto *with = font(index & ~shaped_glyph_t::slanted);
    if (!with || FT_Load_Glyph(with->face, glyph, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0)
      return {};
    auto *slot = with->face->glyph;
    if (slot->format != FT_GLYPH_FORMAT_OUTLINE)
      return {};
    if (index & shaped_glyph_t::slanted)
    {
      const FT_Matrix slant{0x10000, 0x3000, 0, 0x10000};
      FT_Outline_Transform(&slot->outline, &slant);
    }
    const auto field = distance_field(slot->outline, spread_texels);
    const int width = field.width;
    const int height = field.height;
    if (width == 0 || height == 0 || width >= atlas_extent.width || height >= atlas_extent.height)
      return {};
    // Rows of glyphs with a texel between them, so that filtering never reads a neighbour.
    if (shelf_x + width > atlas_extent.width)
    {
      shelf_x = 0;
      shelf_y += shelf_height + 1;
      shelf_height = 0;
    }
    if (shelf_y + height > atlas_extent.height)
    {
      glyphs.clear();
      std::ranges::fill(pixels, std::uint8_t(0));
      shelf_x = shelf_y = shelf_height = 0;
      dirty_top = 0;
      dirty_bottom = atlas_extent.height;
      ++generation;
    }
    for (int row = 0; row < height; ++row)
    {
      const auto *from = field.texels.data() + std::ptrdiff_t(row) * width;
      std::copy(from, from + width, pixels.begin() + std::ptrdiff_t(shelf_y + row) * atlas_extent.width + shelf_x);
    }
    const atlas_glyph_t made{std::uint16_t(shelf_x), std::uint16_t(shelf_y), std::uint16_t(width), std::uint16_t(height), std::int16_t(field.left), std::int16_t(field.top)};
    dirty_top = std::min(dirty_top, shelf_y);
    dirty_bottom = std::max(dirty_bottom, shelf_y + height);
    shelf_x += width + 1;
    shelf_height = std::max(shelf_height, height);
    return made;
  }
};

text_engine_t::text_engine_t()
  : _impl(std::make_unique<impl_t>())
{
}

text_engine_t::~text_engine_t() = default;

std::expected<std::unique_ptr<text_engine_t>, std::string> text_engine_t::create()
{
  std::unique_ptr<text_engine_t> engine(new text_engine_t());
  auto &impl = *engine->_impl;
  if (FT_Init_FreeType(&impl.library) != 0)
    return std::unexpected("FreeType did not start");
  const auto paths = font_paths();
  for (const auto *list : {&paths.regular, &paths.bold})
  {
    std::unique_ptr<font_t> found;
    for (const auto &path : *list)
    {
      found = load(impl.library, path);
      if (found)
        break;
    }
    impl.fonts.push_back(std::move(found));
    impl.paths.emplace_back();
    impl.tried.push_back(true);
  }
  if (!impl.fonts[0])
    return std::unexpected("no font at any known path");
  for (const auto &path : paths.fallback)
  {
    impl.fonts.emplace_back();
    impl.paths.push_back(path);
    impl.tried.push_back(false);
  }
  impl.pixels.resize(std::size_t(atlas_extent.width) * std::size_t(atlas_extent.height));
  return engine;
}

const shaped_text_t &text_engine_t::shape(std::string_view text, bool bold, bool italic)
{
  // A long session passes many names; starting over now and then costs less than keeping an order.
  auto &shaped = _impl->shaped[(bold ? 1 : 0) + (italic ? 2 : 0)];
  if (shaped.size() > 20000)
    shaped.clear();
  auto it = shaped.find(text);
  if (it == shaped.end())
  {
    it = shaped.emplace(text, _impl->shape(std::string(text), bold)).first;
    for (auto &glyph : it->second.glyphs)
      glyph.font |= italic ? shaped_glyph_t::slanted : 0;
  }
  return it->second;
}

const atlas_glyph_t &text_engine_t::glyph(std::uint16_t font, std::uint32_t glyph)
{
  const std::uint64_t key = std::uint64_t(font) << 32 | glyph;
  if (const auto it = _impl->glyphs.find(key); it != _impl->glyphs.end())
    return it->second;
  const auto made = _impl->draw(font, glyph);
  return _impl->glyphs.emplace(key, made).first->second;
}

std::uint32_t text_engine_t::generation() const noexcept
{
  return _impl->generation;
}

std::expected<void, std::string> text_engine_t::upload(gpu::device_t &device, gpu::texture_t texture)
{
  auto &impl = *_impl;
  if (impl.dirty_top >= impl.dirty_bottom)
    return {};
  const std::size_t width = std::size_t(atlas_extent.width);
  const std::size_t rows = std::size_t(impl.dirty_bottom - impl.dirty_top);
  auto sent = device.update(texture, {0, impl.dirty_top, atlas_extent.width, int(rows)}, std::span(impl.pixels).subspan(std::size_t(impl.dirty_top) * width, rows * width));
  if (sent)
  {
    impl.dirty_top = atlas_extent.height;
    impl.dirty_bottom = 0;
  }
  return sent;
}
} // namespace tessera
