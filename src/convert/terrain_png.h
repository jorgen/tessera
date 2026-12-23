#pragma once

#include <cstddef>
#include <span>
#include <vector>

namespace tessera::convert
{
// Heights as read_terrain() wants them: a picture of terrain_side pixels each way. They are rounded to
// 1 / `parts` of a metre, 256 at the most: the finer, the larger the picture.
[[nodiscard]] std::vector<std::byte> write_terrain(std::span<const float> heights, int parts);
} // namespace tessera::convert
