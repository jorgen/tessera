#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "tessera/view.h"

// The quadtree every tile is a node of. Three things are asked of it: which tiles a view needs
// (cover), what is loaded near a tile that is not (quadtree_t), and so what to draw in its place
// (stand_ins).
namespace tessera
{
// A tile where it is shown: `wrap` counts worlds to the east, as the map goes round at low zooms.
struct placed_tile_t
{
  tile_id_t id;
  int wrap = 0;
  friend bool operator==(const placed_tile_t &, const placed_tile_t &) = default;
};

// The tiles that `view` shows, at the zoom that fits it but no deeper than `zoom_most`, those
// nearest the middle first. Found from the root down, passing over whatever is out of view.
[[nodiscard]] std::vector<placed_tile_t> cover(const view_t &view, int zoom_most);

// A value for some of the tiles, in a tree that has only the nodes that lead to one. Finding a tile
// passes its ancestors, and a node with no value below it is not kept, so both "the nearest loaded
// tile that holds this one" and "is anything inside it loaded" cost a walk down and no search.
template <typename T>
class quadtree_t
{
public:
  quadtree_t()
  {
    _nodes.emplace_back();
  }

  T &insert(tile_id_t id, T value)
  {
    std::uint32_t at = 0;
    for (int level = 0; level < id.z; ++level)
    {
      const int quadrant = id.quadrant_at(level);
      if (_nodes[at].children[quadrant] == 0)
      {
        const std::uint32_t made = make_node();
        _nodes[at].children[quadrant] = made;
      }
      at = _nodes[at].children[quadrant];
    }
    _size += _nodes[at].value ? 0 : 1;
    return _nodes[at].value.emplace(std::move(value));
  }

  [[nodiscard]] T *find(tile_id_t id) noexcept
  {
    const auto at = node_of(id);
    return at && _nodes[*at].value ? &*_nodes[*at].value : nullptr;
  }

  // Whether `id` or any tile inside it has a value.
  [[nodiscard]] bool any_within(tile_id_t id) const noexcept
  {
    const auto at = node_of(id);
    return at && (*at != 0 || _size > 0);
  }

  // The deepest tile with a value that holds `id`, itself included.
  [[nodiscard]] std::optional<tile_id_t> nearest(tile_id_t id) const noexcept
  {
    std::optional<tile_id_t> found;
    std::uint32_t at = 0;
    for (int level = 0;; ++level)
    {
      if (_nodes[at].value)
        found = id.ancestor(id.z - level);
      if (level == id.z)
        return found;
      at = _nodes[at].children[id.quadrant_at(level)];
      if (at == 0)
        return found;
    }
  }

  void erase(tile_id_t id)
  {
    std::uint32_t path[32];
    std::uint32_t at = 0;
    for (int level = 0; level < id.z; ++level)
    {
      path[level] = at;
      at = _nodes[at].children[id.quadrant_at(level)];
      if (at == 0)
        return;
    }
    if (!_nodes[at].value)
      return;
    _nodes[at].value.reset();
    --_size;
    for (int level = id.z; level > 0 && _nodes[at].bare(); --level)
    {
      _free.push_back(at);
      at = path[level - 1];
      _nodes[at].children[id.quadrant_at(level - 1)] = 0;
    }
  }

  template <typename Function>
  void each(Function &&function)
  {
    walk(0, {}, function);
  }

  [[nodiscard]] std::size_t size() const noexcept
  {
    return _size;
  }
  // Nodes in use, the root included.
  [[nodiscard]] std::size_t nodes() const noexcept
  {
    return _nodes.size() - _free.size();
  }

private:
  struct node_t
  {
    std::uint32_t children[4] = {}; // 0, the root, is no child
    std::optional<T> value;

    [[nodiscard]] bool bare() const noexcept
    {
      return !value && !children[0] && !children[1] && !children[2] && !children[3];
    }
  };

  std::uint32_t make_node()
  {
    if (_free.empty())
    {
      _nodes.emplace_back();
      return std::uint32_t(_nodes.size() - 1);
    }
    const std::uint32_t at = _free.back();
    _free.pop_back();
    return at;
  }

  [[nodiscard]] std::optional<std::uint32_t> node_of(tile_id_t id) const noexcept
  {
    std::uint32_t at = 0;
    for (int level = 0; level < id.z; ++level)
    {
      at = _nodes[at].children[id.quadrant_at(level)];
      if (at == 0)
        return std::nullopt;
    }
    return at;
  }

  template <typename Function>
  void walk(std::uint32_t at, tile_id_t id, Function &function)
  {
    if (_nodes[at].value)
      function(id, *_nodes[at].value);
    for (int i = 0; i < 4; ++i)
    {
      if (const auto child = _nodes[at].children[i])
        walk(child, id.child(i), function);
    }
  }

  std::vector<node_t> _nodes;
  std::vector<std::uint32_t> _free;
  std::size_t _size = 0;
};

// A tile to draw, and the part of the map it is drawn for: the wanted tile or one inside it. `tile`
// holds `area` or is it.
struct stand_in_t
{
  tile_id_t tile;
  tile_id_t area;
  int wrap = 0;
  friend bool operator==(const stand_in_t &, const stand_in_t &) = default;
};

namespace detail
{
template <typename T>
void stand_in(const quadtree_t<T> &loaded, tile_id_t area, int wrap, int deepest, std::vector<stand_in_t> &out)
{
  const auto nearest = loaded.nearest(area);
  const bool own = nearest && *nearest == area;
  if (!own && area.z < deepest && loaded.any_within(area))
  {
    for (int i = 0; i < 4; ++i)
      stand_in(loaded, area.child(i), wrap, deepest, out);
    return;
  }
  if (nearest)
    out.push_back({*nearest, area, wrap});
}
} // namespace detail

// What to draw for `wanted`, of what is loaded: the tile, or what is loaded up to two levels inside
// it, and for what is left the nearest tile that holds it. The areas never overlap, so nothing is
// drawn twice, and one is missing only where nothing at all is loaded.
template <typename T>
[[nodiscard]] std::vector<stand_in_t> stand_ins(const quadtree_t<T> &loaded, const std::vector<placed_tile_t> &wanted)
{
  std::vector<stand_in_t> out;
  for (const auto &tile : wanted)
    detail::stand_in(loaded, tile.id, tile.wrap, tile.id.z + 2, out);
  return out;
}
} // namespace tessera
