#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "tessera/gpu/gpu.h"

// The OpenGL backend of tessera/gpu/gpu.h: 4.1 core or later, which macOS has too. Nothing is linked.
namespace tessera::gpu
{
// What the window system's own function for it says of a GL function.
using gl_get_proc_t = std::function<void *(const char *name)>;

// The picture of a target. Its first row is the top one, so it is shown as it is, not turned over.
struct gl_view_t
{
  std::uint32_t name = 0;            // a GL_TEXTURE_2D
  std::uint32_t internal_format = 0; // GL_SRGB8_ALPHA8
  // Holds it. The last one is let go of with the context current.
  std::shared_ptr<const void> keep;
};

class gl_device_t : public device_t
{
public:
  [[nodiscard]] virtual gl_view_t view(target_t target) const = 0;
};

// On a context the program has, which is current now and at every call after, the destructor too.
// Every call sets the state it needs and puts none back. If that context goes first, as one does with
// its window, calls fail and the destructor has nothing left to do; GLX's cannot be told to be gone, so
// there the device goes before the context.
[[nodiscard]] result_t<std::unique_ptr<gl_device_t>> create_gl_device(gl_get_proc_t get_proc);
// With a context of its own and no window: WGL on Windows, EGL on Linux. It makes that context
// current when it is called.
[[nodiscard]] result_t<std::unique_ptr<gl_device_t>> create_gl_device();
} // namespace tessera::gpu
