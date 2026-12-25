#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// The shape of one building's roof out of the points measured on it.
namespace tessera
{
// Metres, from a corner of the building's own: x east, y south, z up.
struct roof_point_t
{
  float x = 0;
  float y = 0;
  float z = 0;
};

// A plan of the building cut in two by a line, and each part again, until each part is one plane.
class roof_t
{
public:
  struct node_t
  {
    // The line x * nx + y * ny = d. What is over d is on the side of `after`.
    double nx = 0;
    double ny = 0;
    double d = 0;
    int before = -1; // the nodes on both sides; -1 in a part that is not cut
    int after = -1;
    int plane = 0;
    // How far down and up the points of a part go: no further out does it follow its plane.
    double low = 0;
    double high = 0;
  };
  struct plane_t
  {
    double a = 0; // z = a * x + b * y + c
    double b = 0;
    double c = 0;
  };

  // Of at least three points. `rings` are the outline and its yards: the ways the walls go are the ways a
  // roof is likely to. What fits no planes is level, higher than most of its points and lower than its chimneys.
  [[nodiscard]] static roof_t fit(std::span<const std::vector<std::array<double, 2>>> rings, std::vector<roof_point_t> points);

  // Which node's part a place is in.
  [[nodiscard]] int part_at(double x, double y) const noexcept;
  // How high that part is there.
  [[nodiscard]] double height(int part, double x, double y) const noexcept;

  // The first is all of the building.
  std::vector<node_t> nodes;
  std::vector<plane_t> planes;
  double high = 0; // of all parts
};
} // namespace tessera
