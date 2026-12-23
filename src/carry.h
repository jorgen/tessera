#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "tessera/geometry.h"
#include "tessera/style.h"

// A style and a tile's mesh as bytes, for a worker in a browser: it has a memory of its own, and all
// that goes between the two is a message. Both ends are built together and run on one machine, so
// this is no file format.
//
// each_field() names the fields of what is not plain bytes. A field too many or too few there does
// not compile, so one that is added to a style cannot be left behind without a word.
namespace tessera::carry
{
template <typename T>
concept plain = std::is_trivially_copyable_v<T> && !std::is_pointer_v<T> && !std::is_same_v<T, std::string_view>;

template <typename T, typename Function>
  requires(!plain<std::remove_const_t<T>>)
void each_field(T &value, Function &&f)
{
  using type = std::remove_const_t<T>;
  if constexpr (std::is_same_v<type, by_zoom_t>)
  {
    auto &[stops] = value;
    f(stops);
  }
  else if constexpr (std::is_same_v<type, filter_t>)
  {
    auto &[layer, key, kinds, flags, admin_level] = value;
    f(layer), f(key), f(kinds), f(flags), f(admin_level);
  }
  else if constexpr (std::is_same_v<type, shape_t>)
  {
    auto &[kind, filter, least_area, shore] = value;
    f(kind), f(filter), f(least_area), f(shore);
  }
  else if constexpr (std::is_same_v<type, layer_t>)
  {
    auto &[shape, color, width, edge, dash, gap, zoom_from, zoom_to, fade, form, soft, shift] = value;
    f(shape), f(color), f(width), f(edge), f(dash), f(gap), f(zoom_from), f(zoom_to);
    f(fade), f(form), f(soft), f(shift);
  }
  else if constexpr (std::is_same_v<type, label_style_t>)
  {
    auto &[filter, size, color, halo, bold, along, priority, zoom_from, zoom_to, field, italic, capitals, spacing, least_size, room, wrap, plate, plate_edge, dot] = value;
    f(filter), f(size), f(color), f(halo), f(bold), f(along), f(priority), f(zoom_from), f(zoom_to);
    f(field), f(italic), f(capitals), f(spacing), f(least_size), f(room), f(wrap), f(plate), f(plate_edge), f(dot);
  }
  else if constexpr (std::is_same_v<type, style_t>)
  {
    auto &[background, shapes, layers, labels, language, buildings, relief] = value;
    f(background), f(shapes), f(layers), f(labels), f(language), f(buildings), f(relief);
  }
  else if constexpr (std::is_same_v<type, tile_label_t>)
  {
    auto &[style, text, points, population, area] = value;
    f(style), f(text), f(points), f(population), f(area);
  }
  else if constexpr (std::is_same_v<type, outlines_t>)
  {
    auto &[corners, rings, buildings] = value;
    f(corners), f(rings), f(buildings);
  }
  else if constexpr (std::is_same_v<type, tile_mesh_t>)
  {
    auto &[vertices, indices, segments, shapes, labels, outlines] = value;
    f(vertices), f(indices), f(segments), f(shapes), f(labels), f(outlines);
  }
  else
  {
    static_assert(!sizeof(type), "each_field() does not know this one");
  }
}

class writer_t
{
public:
  std::vector<std::byte> bytes;

  template <plain T>
  void operator()(const T &value)
  {
    put(&value, sizeof(value));
  }
  void operator()(const std::string &text)
  {
    (*this)(std::uint32_t(text.size()));
    put(text.data(), text.size());
  }
  template <typename A, typename B>
    requires(!plain<std::pair<A, B>>)
  void operator()(const std::pair<A, B> &both)
  {
    (*this)(both.first);
    (*this)(both.second);
  }
  template <typename T>
  void operator()(const std::vector<T> &values)
  {
    (*this)(std::uint32_t(values.size()));
    if constexpr (plain<T>)
    {
      put(values.data(), values.size() * sizeof(T));
    }
    else
    {
      for (const auto &value : values)
        (*this)(value);
    }
  }
  template <typename T>
    requires(!plain<T>)
  void operator()(const T &value)
  {
    each_field(value, *this);
  }

private:
  void put(const void *data, std::size_t size)
  {
    const auto *from = static_cast<const std::byte *>(data);
    bytes.insert(bytes.end(), from, from + size);
  }
};

class reader_t
{
public:
  explicit reader_t(std::span<const std::byte> bytes)
    : _rest(bytes)
  {
  }

  // Whether there was enough for all that was read, and nothing is over.
  [[nodiscard]] bool finished() const noexcept
  {
    return _whole && _rest.empty();
  }

  template <plain T>
  void operator()(T &value)
  {
    take(&value, sizeof(value));
  }
  void operator()(std::string &text)
  {
    text.resize(count(1));
    take(text.data(), text.size());
  }
  template <typename A, typename B>
    requires(!plain<std::pair<A, B>>)
  void operator()(std::pair<A, B> &both)
  {
    (*this)(both.first);
    (*this)(both.second);
  }
  template <typename T>
  void operator()(std::vector<T> &values)
  {
    values.resize(count(plain<T> ? sizeof(T) : 1));
    if constexpr (plain<T>)
    {
      take(values.data(), values.size() * sizeof(T));
    }
    else
    {
      for (auto &value : values)
        (*this)(value);
    }
  }
  template <typename T>
    requires(!plain<T>)
  void operator()(T &value)
  {
    each_field(value, *this);
  }

private:
  // How many there are, or none where there is no room left for so many.
  std::size_t count(std::size_t least)
  {
    std::uint32_t out = 0;
    (*this)(out);
    if (out <= _rest.size() / least)
      return out;
    _whole = false;
    return 0;
  }

  void take(void *to, std::size_t size)
  {
    if (size > _rest.size())
    {
      _whole = false;
      _rest = {};
      return;
    }
    if (size > 0)
      std::memcpy(to, _rest.data(), size);
    _rest = _rest.subspan(size);
  }

  std::span<const std::byte> _rest;
  bool _whole = true;
};
} // namespace tessera::carry
