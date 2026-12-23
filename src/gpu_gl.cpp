#include "tessera/gpu/gl.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

#if defined(_WIN32)
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define TESSERA_GL_CALL __stdcall
#else
#include <dlfcn.h>
#define TESSERA_GL_CALL
#endif

#include "shaders/map_glsl.h"

namespace tessera::gpu
{
namespace
{
// ---- the part of GL 4.1 core that is used here. No system's own header has all of it.

using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLintptr = std::intptr_t;
using GLsizeiptr = std::intptr_t;
using GLsync = void *;

constexpr GLenum gl_no_error = 0;
constexpr GLenum gl_triangles = 0x0004;
constexpr GLbitfield gl_depth_buffer_bit = 0x0100;
constexpr GLenum gl_lequal = 0x0203;
constexpr GLenum gl_one = 1;
constexpr GLenum gl_one_minus_src_alpha = 0x0303;
constexpr GLenum gl_front_and_back = 0x0408;
constexpr GLenum gl_cull_face = 0x0B44;
constexpr GLenum gl_depth_test = 0x0B71;
constexpr GLenum gl_stencil_test = 0x0B90;
constexpr GLenum gl_dither = 0x0BD0;
constexpr GLenum gl_blend = 0x0BE2;
constexpr GLenum gl_color_logic_op = 0x0BF2;
constexpr GLenum gl_scissor_test = 0x0C11;
constexpr GLenum gl_unpack_swap_bytes = 0x0CF0;
constexpr GLenum gl_unpack_row_length = 0x0CF2;
constexpr GLenum gl_unpack_skip_rows = 0x0CF3;
constexpr GLenum gl_unpack_skip_pixels = 0x0CF4;
constexpr GLenum gl_unpack_alignment = 0x0CF5;
constexpr GLenum gl_pack_swap_bytes = 0x0D00;
constexpr GLenum gl_pack_row_length = 0x0D02;
constexpr GLenum gl_pack_skip_rows = 0x0D03;
constexpr GLenum gl_pack_skip_pixels = 0x0D04;
constexpr GLenum gl_pack_alignment = 0x0D05;
constexpr GLenum gl_texture_2d = 0x0DE1;
constexpr GLenum gl_short = 0x1402;
constexpr GLenum gl_unsigned_byte = 0x1401;
constexpr GLenum gl_unsigned_short = 0x1403;
constexpr GLenum gl_unsigned_int = 0x1405;
constexpr GLenum gl_float = 0x1406;
constexpr GLenum gl_red = 0x1903;
constexpr GLenum gl_rgba = 0x1908;
constexpr GLenum gl_fill = 0x1B02;
constexpr GLenum gl_renderer = 0x1F01;
constexpr GLint gl_nearest = 0x2600;
constexpr GLint gl_linear = 0x2601;
constexpr GLenum gl_texture_mag_filter = 0x2800;
constexpr GLenum gl_texture_min_filter = 0x2801;
constexpr GLenum gl_texture_wrap_s = 0x2802;
constexpr GLenum gl_texture_wrap_t = 0x2803;
constexpr GLbitfield gl_color_buffer_bit = 0x4000;
constexpr GLenum gl_func_add = 0x8006;
constexpr GLenum gl_polygon_offset_fill = 0x8037;
constexpr GLenum gl_multisample = 0x809D;
constexpr GLenum gl_sample_alpha_to_coverage = 0x809E;
constexpr GLenum gl_sample_alpha_to_one = 0x809F;
constexpr GLenum gl_sample_coverage = 0x80A0;
constexpr GLint gl_clamp_to_edge = 0x812F;
constexpr GLenum gl_major_version = 0x821B;
constexpr GLenum gl_minor_version = 0x821C;
constexpr GLenum gl_r8 = 0x8229;
constexpr GLenum gl_debug_output_synchronous = 0x8242;
constexpr GLenum gl_texture0 = 0x84C0;
constexpr GLenum gl_depth_clamp = 0x864F;
constexpr GLenum gl_array_buffer = 0x8892;
constexpr GLenum gl_element_array_buffer = 0x8893;
constexpr GLenum gl_stream_draw = 0x88E0;
constexpr GLenum gl_static_draw = 0x88E4;
constexpr GLenum gl_pixel_pack_buffer = 0x88EB;
constexpr GLenum gl_pixel_unpack_buffer = 0x88EC;
constexpr GLenum gl_uniform_buffer = 0x8A11;
constexpr GLenum gl_uniform_buffer_offset_alignment = 0x8A34;
constexpr GLenum gl_fragment_shader = 0x8B30;
constexpr GLenum gl_vertex_shader = 0x8B31;
constexpr GLenum gl_compile_status = 0x8B81;
constexpr GLenum gl_link_status = 0x8B82;
constexpr GLenum gl_sample_shading = 0x8C36;
constexpr GLenum gl_srgb8_alpha8 = 0x8C43;
constexpr GLenum gl_rasterizer_discard = 0x8C89;
constexpr GLenum gl_lower_left = 0x8CA1;
constexpr GLenum gl_read_framebuffer = 0x8CA8;
constexpr GLenum gl_draw_framebuffer = 0x8CA9;
constexpr GLenum gl_depth_component32f = 0x8CAC;
constexpr GLenum gl_framebuffer_complete = 0x8CD5;
constexpr GLenum gl_color_attachment0 = 0x8CE0;
constexpr GLenum gl_depth_attachment = 0x8D00;
constexpr GLenum gl_framebuffer = 0x8D40;
constexpr GLenum gl_renderbuffer = 0x8D41;
constexpr GLenum gl_framebuffer_srgb = 0x8DB9;
constexpr GLenum gl_sample_mask = 0x8E51;
constexpr GLenum gl_primitive_restart = 0x8F9D;
constexpr GLenum gl_sync_gpu_commands_complete = 0x9117;
constexpr GLenum gl_timeout_expired = 0x911B;
constexpr GLenum gl_wait_failed = 0x911D;
constexpr GLbitfield gl_sync_flush_commands_bit = 0x0001;
constexpr GLenum gl_debug_severity_notification = 0x826B;
constexpr GLenum gl_debug_output = 0x92E0;
constexpr GLenum gl_negative_one_to_one = 0x935E;
constexpr GLuint gl_invalid_index = 0xFFFFFFFFu;

#define TESSERA_GL_FUNCTIONS(X)                                                                                                                                                                                            \
  X(GLenum, GetError, ())                                                                                                                                                                                                  \
  X(const unsigned char *, GetString, (GLenum))                                                                                                                                                                            \
  X(void, GetIntegerv, (GLenum, GLint *))                                                                                                                                                                                  \
  X(void, Enable, (GLenum))                                                                                                                                                                                                \
  X(void, Disable, (GLenum))                                                                                                                                                                                               \
  X(void, Viewport, (GLint, GLint, GLsizei, GLsizei))                                                                                                                                                                      \
  X(void, ClearColor, (float, float, float, float))                                                                                                                                                                        \
  X(void, ClearDepthf, (float))                                                                                                                                                                                            \
  X(void, Clear, (GLbitfield))                                                                                                                                                                                             \
  X(void, BlendFunc, (GLenum, GLenum))                                                                                                                                                                                     \
  X(void, BlendEquation, (GLenum))                                                                                                                                                                                         \
  X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean))                                                                                                                                                         \
  X(void, DepthFunc, (GLenum))                                                                                                                                                                                             \
  X(void, DepthMask, (GLboolean))                                                                                                                                                                                          \
  X(void, DepthRangef, (float, float))                                                                                                                                                                                     \
  X(void, PolygonMode, (GLenum, GLenum))                                                                                                                                                                                   \
  X(void, PixelStorei, (GLenum, GLint))                                                                                                                                                                                    \
  X(void, Flush, ())                                                                                                                                                                                                       \
  X(GLuint, CreateShader, (GLenum))                                                                                                                                                                                        \
  X(void, ShaderSource, (GLuint, GLsizei, const char *const *, const GLint *))                                                                                                                                             \
  X(void, CompileShader, (GLuint))                                                                                                                                                                                         \
  X(void, GetShaderiv, (GLuint, GLenum, GLint *))                                                                                                                                                                          \
  X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, char *))                                                                                                                                                          \
  X(void, DeleteShader, (GLuint))                                                                                                                                                                                          \
  X(GLuint, CreateProgram, ())                                                                                                                                                                                             \
  X(void, AttachShader, (GLuint, GLuint))                                                                                                                                                                                  \
  X(void, LinkProgram, (GLuint))                                                                                                                                                                                           \
  X(void, GetProgramiv, (GLuint, GLenum, GLint *))                                                                                                                                                                         \
  X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, char *))                                                                                                                                                         \
  X(void, DeleteProgram, (GLuint))                                                                                                                                                                                         \
  X(void, UseProgram, (GLuint))                                                                                                                                                                                            \
  X(GLint, GetUniformLocation, (GLuint, const char *))                                                                                                                                                                     \
  X(void, Uniform1i, (GLint, GLint))                                                                                                                                                                                       \
  X(GLuint, GetUniformBlockIndex, (GLuint, const char *))                                                                                                                                                                  \
  X(void, UniformBlockBinding, (GLuint, GLuint, GLuint))                                                                                                                                                                   \
  X(void, GenVertexArrays, (GLsizei, GLuint *))                                                                                                                                                                            \
  X(void, BindVertexArray, (GLuint))                                                                                                                                                                                       \
  X(void, DeleteVertexArrays, (GLsizei, const GLuint *))                                                                                                                                                                   \
  X(void, EnableVertexAttribArray, (GLuint))                                                                                                                                                                               \
  X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))                                                                                                                                  \
  X(void, VertexAttribIPointer, (GLuint, GLint, GLenum, GLsizei, const void *))                                                                                                                                            \
  X(void, VertexAttribDivisor, (GLuint, GLuint))                                                                                                                                                                           \
  X(void, GenBuffers, (GLsizei, GLuint *))                                                                                                                                                                                 \
  X(void, BindBuffer, (GLenum, GLuint))                                                                                                                                                                                    \
  X(void, BindBufferRange, (GLenum, GLuint, GLuint, GLintptr, GLsizeiptr))                                                                                                                                                 \
  X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum))                                                                                                                                                          \
  X(void, DeleteBuffers, (GLsizei, const GLuint *))                                                                                                                                                                        \
  X(void, GenTextures, (GLsizei, GLuint *))                                                                                                                                                                                \
  X(void, ActiveTexture, (GLenum))                                                                                                                                                                                         \
  X(void, BindTexture, (GLenum, GLuint))                                                                                                                                                                                   \
  X(void, BindSampler, (GLuint, GLuint))                                                                                                                                                                                   \
  X(void, GenSamplers, (GLsizei, GLuint *))                                                                                                                                                                                \
  X(void, SamplerParameteri, (GLuint, GLenum, GLint))                                                                                                                                                                      \
  X(void, DeleteSamplers, (GLsizei, const GLuint *))                                                                                                                                                                       \
  X(void, TexParameteri, (GLenum, GLenum, GLint))                                                                                                                                                                          \
  X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *))                                                                                                                       \
  X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *))                                                                                                                    \
  X(void, DeleteTextures, (GLsizei, const GLuint *))                                                                                                                                                                       \
  X(void, GenRenderbuffers, (GLsizei, GLuint *))                                                                                                                                                                           \
  X(void, BindRenderbuffer, (GLenum, GLuint))                                                                                                                                                                              \
  X(void, RenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei))                                                                                                                                     \
  X(void, DeleteRenderbuffers, (GLsizei, const GLuint *))                                                                                                                                                                  \
  X(void, GenFramebuffers, (GLsizei, GLuint *))                                                                                                                                                                            \
  X(void, BindFramebuffer, (GLenum, GLuint))                                                                                                                                                                               \
  X(void, FramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint))                                                                                                                                                       \
  X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))                                                                                                                                                   \
  X(GLenum, CheckFramebufferStatus, (GLenum))                                                                                                                                                                              \
  X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))                                                                                                                   \
  X(void, DeleteFramebuffers, (GLsizei, const GLuint *))                                                                                                                                                                   \
  X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *))                                                                                                                                            \
  X(void, DrawElements, (GLenum, GLsizei, GLenum, const void *))                                                                                                                                                           \
  X(void, DrawArraysInstanced, (GLenum, GLint, GLsizei, GLsizei))                                                                                                                                                          \
  X(GLsync, FenceSync, (GLenum, GLbitfield))                                                                                                                                                                               \
  X(GLenum, ClientWaitSync, (GLsync, GLbitfield, std::uint64_t))                                                                                                                                                           \
  X(void, DeleteSync, (GLsync))

using debug_callback_t = void(TESSERA_GL_CALL *)(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const char *message, const void *user);

constexpr GLenum target_format = gl_srgb8_alpha8;
constexpr GLsizei target_samples = 4;
// Of render(), and a frame of a map with heights is some of those: the CPU should not have to wait for
// its own.
constexpr std::size_t frames_in_flight = 8;

std::string error_text(GLenum error)
{
  switch (error)
  {
  case 0x0500:
    return "GL_INVALID_ENUM";
  case 0x0501:
    return "GL_INVALID_VALUE";
  case 0x0502:
    return "GL_INVALID_OPERATION";
  case 0x0505:
    return "GL_OUT_OF_MEMORY";
  case 0x0506:
    return "GL_INVALID_FRAMEBUFFER_OPERATION";
  case 0x0507:
    return "GL_CONTEXT_LOST";
  default:
    return "GL error " + std::to_string(error);
  }
}

bool debugging()
{
  const char *asked = std::getenv("TESSERA_GL_DEBUG");
  return asked && std::string_view(asked) == "1";
}

// ---- the system's side: which context is current, and a context with no window to show it.

#if defined(_WIN32)
struct wgl_t
{
  HMODULE library = LoadLibraryA("opengl32.dll");
  HGLRC(WINAPI *create_context)(HDC) = nullptr;
  BOOL(WINAPI *delete_context)(HGLRC) = nullptr;
  BOOL(WINAPI *make_current)(HDC, HGLRC) = nullptr;
  HGLRC(WINAPI *get_current_context)() = nullptr;
  PROC(WINAPI *get_proc_address)(LPCSTR) = nullptr;
  bool complete = false;

  wgl_t()
  {
    const auto load = [&](auto &function, const char *name)
    {
      function = library ? reinterpret_cast<std::remove_reference_t<decltype(function)>>(reinterpret_cast<void *>(GetProcAddress(library, name))) : nullptr;
      return function != nullptr;
    };
    complete = load(create_context, "wglCreateContext") && load(delete_context, "wglDeleteContext") && load(make_current, "wglMakeCurrent") && load(get_current_context, "wglGetCurrentContext") &&
               load(get_proc_address, "wglGetProcAddress");
  }
};

const wgl_t &wgl()
{
  static const wgl_t loaded;
  return loaded;
}

void *current_context()
{
  return wgl().complete ? wgl().get_current_context() : nullptr;
}

// A context needs a device context with a pixel format, and only a window has one: it is never
// shown, and its format does not matter, since nothing is drawn into it.
class own_context_t
{
public:
  own_context_t() = default;
  own_context_t(const own_context_t &) = delete;
  own_context_t &operator=(const own_context_t &) = delete;
  ~own_context_t()
  {
    if (_context)
    {
      if (wgl().get_current_context() == _context)
        wgl().make_current(nullptr, nullptr);
      wgl().delete_context(_context);
    }
    if (_dc)
      ReleaseDC(_window, _dc);
    if (_window)
      DestroyWindow(_window);
  }

  result_t<void> open()
  {
    if (!wgl().complete)
      return std::unexpected("no OpenGL on this system");
    _window = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr);
    _dc = _window ? GetDC(_window) : nullptr;
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 24;
    if (!_dc || !SetPixelFormat(_dc, ChoosePixelFormat(_dc, &format), &format))
      return std::unexpected("no window that OpenGL can use");
    // The function that makes a context of a version is only told to a context.
    const HGLRC first = wgl().create_context(_dc);
    if (!first || !wgl().make_current(_dc, first))
    {
      if (first)
        wgl().delete_context(first);
      return std::unexpected("wglCreateContext failed: error " + std::to_string(GetLastError()));
    }
    using create_t = HGLRC(WINAPI *)(HDC, HGLRC, const int *);
    const auto create = reinterpret_cast<create_t>(reinterpret_cast<void *>(wgl().get_proc_address("wglCreateContextAttribsARB")));
    constexpr int major_version = 0x2091, minor_version = 0x2092, flags = 0x2094, profile = 0x9126;
    const int attributes[] = {major_version, 4, minor_version, 1, profile, 1 /* core */, flags, debugging() ? 1 : 0, 0};
    _context = create ? create(_dc, nullptr, attributes) : nullptr;
    wgl().make_current(nullptr, nullptr);
    wgl().delete_context(first);
    if (!_context)
      return std::unexpected("the driver makes no OpenGL 4.1 core context");
    return {};
  }

  [[nodiscard]] bool make_current() const
  {
    return wgl().get_current_context() == _context || wgl().make_current(_dc, _context);
  }

  // The functions of GL 1.1 are the library's own, and the rest the driver's.
  static void *get_proc(const char *name)
  {
    const auto found = reinterpret_cast<std::intptr_t>(wgl().get_proc_address(name));
    if (found >= -1 && found <= 3)
      return reinterpret_cast<void *>(GetProcAddress(wgl().library, name));
    return reinterpret_cast<void *>(found);
  }

private:
  HWND _window = nullptr;
  HDC _dc = nullptr;
  HGLRC _context = nullptr;
};
#elif defined(__APPLE__)
struct cgl_t
{
  void *library = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_NOW | RTLD_LOCAL);
  int (*choose_pixel_format)(const int *, void **, GLint *) = nullptr;
  int (*destroy_pixel_format)(void *) = nullptr;
  int (*create_context)(void *, void *, void **) = nullptr;
  int (*destroy_context)(void *) = nullptr;
  int (*set_current_context)(void *) = nullptr;
  void *(*get_current_context)() = nullptr;
  bool complete = false;

  cgl_t()
  {
    const auto load = [&](auto &function, const char *name)
    {
      function = library ? reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name)) : nullptr;
      return function != nullptr;
    };
    complete = load(choose_pixel_format, "CGLChoosePixelFormat") && load(destroy_pixel_format, "CGLDestroyPixelFormat") && load(create_context, "CGLCreateContext") && load(destroy_context, "CGLDestroyContext") &&
               load(set_current_context, "CGLSetCurrentContext") && load(get_current_context, "CGLGetCurrentContext");
  }
};

const cgl_t &cgl()
{
  static const cgl_t loaded;
  return loaded;
}

void *current_context()
{
  return cgl().complete ? cgl().get_current_context() : nullptr;
}

class own_context_t
{
public:
  own_context_t() = default;
  own_context_t(const own_context_t &) = delete;
  own_context_t &operator=(const own_context_t &) = delete;
  ~own_context_t()
  {
    if (!_context)
      return;
    if (cgl().get_current_context() == _context)
      cgl().set_current_context(nullptr);
    cgl().destroy_context(_context);
  }

  result_t<void> open()
  {
    if (!cgl().complete)
      return std::unexpected("no OpenGL on this system");
    constexpr int opengl_profile = 99, version_4_core = 0x4100;
    const int attributes[] = {opengl_profile, version_4_core, 0};
    void *format = nullptr;
    GLint count = 0;
    if (cgl().choose_pixel_format(attributes, &format, &count) != 0 || !format)
      return std::unexpected("the system has no OpenGL 4.1 core");
    const int failed = cgl().create_context(format, nullptr, &_context);
    cgl().destroy_pixel_format(format);
    if (failed != 0 || !_context)
      return std::unexpected("CGLCreateContext failed: error " + std::to_string(failed));
    return {};
  }

  [[nodiscard]] bool make_current() const
  {
    return cgl().get_current_context() == _context || cgl().set_current_context(_context) == 0;
  }

  static void *get_proc(const char *name)
  {
    return dlsym(cgl().library, name);
  }

private:
  void *_context = nullptr;
};
#else
struct egl_t
{
  void *library = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
  void *(*get_proc_address)(const char *) = nullptr;
  void *(*get_display)(void *) = nullptr;
  const char *(*query_string)(void *, int) = nullptr;
  unsigned (*initialize)(void *, int *, int *) = nullptr;
  unsigned (*bind_api)(unsigned) = nullptr;
  unsigned (*choose_config)(void *, const int *, void **, int, int *) = nullptr;
  void *(*create_context)(void *, void *, void *, const int *) = nullptr;
  unsigned (*destroy_context)(void *, void *) = nullptr;
  void *(*create_pbuffer)(void *, void *, const int *) = nullptr;
  unsigned (*destroy_surface)(void *, void *) = nullptr;
  unsigned (*make_current)(void *, void *, void *, void *) = nullptr;
  void *(*get_current_context)() = nullptr;
  bool complete = false;

  egl_t()
  {
    const auto load = [&](auto &function, const char *name)
    {
      function = library ? reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name)) : nullptr;
      return function != nullptr;
    };
    complete = load(get_proc_address, "eglGetProcAddress") && load(get_display, "eglGetDisplay") && load(query_string, "eglQueryString") && load(initialize, "eglInitialize") && load(bind_api, "eglBindAPI") &&
               load(choose_config, "eglChooseConfig") && load(create_context, "eglCreateContext") && load(destroy_context, "eglDestroyContext") && load(create_pbuffer, "eglCreatePbufferSurface") &&
               load(destroy_surface, "eglDestroySurface") && load(make_current, "eglMakeCurrent") && load(get_current_context, "eglGetCurrentContext");
  }

  // The places a context could be made, best first: a GPU itself, which needs no display server;
  // Mesa's platform for a machine with none; whatever the system calls its default. A display is one
  // for the whole process, so it is never terminated: that would end it for everybody.
  [[nodiscard]] std::vector<void *> displays() const
  {
    constexpr unsigned platform_device = 0x313F, platform_surfaceless = 0x31DD;
    constexpr int extensions = 0x3055;
    std::vector<void *> out;
    const char *text = query_string(nullptr, extensions);
    const std::string_view has = text ? text : "";
    using platform_display_t = void *(*)(unsigned, void *, const int *);
    using query_devices_t = unsigned (*)(int, void **, int *);
    const auto platform_display = reinterpret_cast<platform_display_t>(get_proc_address("eglGetPlatformDisplayEXT"));
    const auto query_devices = reinterpret_cast<query_devices_t>(get_proc_address("eglQueryDevicesEXT"));
    if (platform_display && query_devices && has.contains("EGL_EXT_platform_device"))
    {
      void *devices[16]{};
      int count = 0;
      if (query_devices(16, devices, &count))
      {
        for (int i = 0; i < count; ++i)
          out.push_back(platform_display(platform_device, devices[i], nullptr));
      }
    }
    if (platform_display && has.contains("EGL_MESA_platform_surfaceless"))
      out.push_back(platform_display(platform_surfaceless, nullptr, nullptr));
    out.push_back(get_display(nullptr));
    std::erase(out, nullptr);
    return out;
  }
};

constexpr unsigned egl_opengl_api = 0x30A2;

const egl_t &egl()
{
  static const egl_t loaded;
  return loaded;
}

void *current_context()
{
  // Asked of the API that is bound, which is a thread's own and starts as GLES.
  return egl().complete && egl().bind_api(egl_opengl_api) ? egl().get_current_context() : nullptr;
}

class own_context_t
{
public:
  own_context_t() = default;
  own_context_t(const own_context_t &) = delete;
  own_context_t &operator=(const own_context_t &) = delete;
  ~own_context_t()
  {
    close();
  }

  result_t<void> open()
  {
    if (!egl().complete)
      return std::unexpected("no EGL on this system");
    for (void *display : egl().displays())
    {
      if (egl().initialize(display, nullptr, nullptr) && open_on(display))
        return {};
      close();
    }
    return std::unexpected("EGL makes no OpenGL 4.1 core context");
  }

  [[nodiscard]] bool make_current() const
  {
    return current_context() == _context || egl().make_current(_display, _surface, _surface, _context);
  }

  static void *get_proc(const char *name)
  {
    return egl().get_proc_address(name);
  }

private:
  // Nothing is drawn into the surface: it is there for a driver that wants one to make a context
  // current.
  bool open_on(void *display)
  {
    constexpr int none = 0x3038, surface_type = 0x3033, pbuffer_bit = 1, renderable_type = 0x3040, opengl_bit = 8, width = 0x3057, height = 0x3056;
    constexpr int major_version = 0x3098, minor_version = 0x30FB, profile_mask = 0x30FD, core_profile = 1, debug = 0x31B0;
    _display = display;
    const int wanted[] = {surface_type, pbuffer_bit, renderable_type, opengl_bit, none};
    void *config = nullptr;
    int count = 0;
    if (!egl().bind_api(egl_opengl_api) || !egl().choose_config(display, wanted, &config, 1, &count) || count == 0)
      return false;
    const int context[] = {major_version, 4, minor_version, 1, profile_mask, core_profile, debugging() ? debug : none, 1, none};
    const int surface[] = {width, 1, height, 1, none};
    _context = egl().create_context(display, config, nullptr, context);
    _surface = _context ? egl().create_pbuffer(display, config, surface) : nullptr;
    return _surface && make_current();
  }

  void close()
  {
    if (_context && current_context() == _context)
      egl().make_current(_display, nullptr, nullptr, nullptr);
    if (_surface)
      egl().destroy_surface(_display, _surface);
    if (_context)
      egl().destroy_context(_display, _context);
    _surface = _context = nullptr;
  }

  void *_display = nullptr;
  void *_surface = nullptr;
  void *_context = nullptr;
};
#endif

void TESSERA_GL_CALL print_message(GLenum, GLenum, GLuint, GLenum severity, GLsizei, const char *message, const void *)
{
  if (severity != gl_debug_severity_notification)
    std::fprintf(stderr, "tessera: GL: %s\n", message);
}

// The functions and the context they are for. Everything made in the context holds this, so it goes
// last.
struct core_t
{
  std::unique_ptr<own_context_t> own;
  // The program's, when it lent one; null too if it is of a kind this cannot ask for (GLX).
  void *lent = nullptr;
  std::string name;
  GLint uniform_alignment = 256;

#define X(result, function, arguments) result(TESSERA_GL_CALL *function) arguments = nullptr;
  TESSERA_GL_FUNCTIONS(X)
#undef X
  // Of GL 4.5: null where nobody can have changed what it sets.
  void(TESSERA_GL_CALL *ClipControl)(GLenum, GLenum) = nullptr;

  // Whether GL may be called. A lent context can be gone before the device is, with its window, and
  // everything in it went with it: then there is nothing to delete, and nothing to delete it with.
  [[nodiscard]] bool usable() const
  {
    if (own)
      return own->make_current();
    return !lent || current_context() == lent;
  }

  result_t<void> load(const gl_get_proc_t &get_proc)
  {
#define X(result, function, arguments)                                                                                                                                                                                     \
  function = reinterpret_cast<result(TESSERA_GL_CALL *) arguments>(get_proc("gl" #function));                                                                                                                              \
  if (!function)                                                                                                                                                                                                           \
    return std::unexpected("this OpenGL has no gl" #function);
    TESSERA_GL_FUNCTIONS(X)
#undef X
    ClipControl = reinterpret_cast<decltype(ClipControl)>(get_proc("glClipControl"));
    forget_errors();
    GLint major = 0, minor = 0;
    GetIntegerv(gl_major_version, &major);
    GetIntegerv(gl_minor_version, &minor);
    if (major < 4 || (major == 4 && minor < 1))
      return std::unexpected("this OpenGL is " + std::to_string(major) + "." + std::to_string(minor) + ", and 4.1 is needed");
    const auto *renderer = GetString(gl_renderer);
    name = std::string("gl: ") + (renderer ? reinterpret_cast<const char *>(renderer) : "?");
    GetIntegerv(gl_uniform_buffer_offset_alignment, &uniform_alignment);
    if (debugging())
    {
      using set_callback_t = void(TESSERA_GL_CALL *)(debug_callback_t, const void *);
      if (const auto set = reinterpret_cast<set_callback_t>(get_proc("glDebugMessageCallback")))
      {
        Enable(gl_debug_output);
        Enable(gl_debug_output_synchronous);
        set(print_message, nullptr);
        forget_errors();
      }
      else
      {
        std::fprintf(stderr, "tessera: this OpenGL has no debug messages\n");
      }
    }
    return {};
  }

  // One that was left unread would be taken for an error of what comes next. A lost context has no
  // end of them.
  void forget_errors() const
  {
    for (int i = 0; i < 16 && GetError() != gl_no_error; ++i)
    {
    }
  }

  [[nodiscard]] result_t<void> check(const char *what) const
  {
    if (const auto error = GetError(); error != gl_no_error)
      return std::unexpected(std::string(what) + " failed: " + error_text(error));
    return {};
  }

  // Texels come from the pointer that is given, in rows with nothing between them.
  void plain_unpack() const
  {
    BindBuffer(gl_pixel_unpack_buffer, 0);
    PixelStorei(gl_unpack_swap_bytes, 0);
    PixelStorei(gl_unpack_alignment, 1);
    PixelStorei(gl_unpack_row_length, 0);
    PixelStorei(gl_unpack_skip_rows, 0);
    PixelStorei(gl_unpack_skip_pixels, 0);
  }
};

struct texture_object_t
{
  std::shared_ptr<core_t> core;
  GLuint name = 0;
  extent_t extent;

  texture_object_t() = default;
  texture_object_t(const texture_object_t &) = delete;
  texture_object_t &operator=(const texture_object_t &) = delete;
  ~texture_object_t()
  {
    if (name && core->usable())
      core->DeleteTextures(1, &name);
  }
};

result_t<std::shared_ptr<texture_object_t>> make_texture(const std::shared_ptr<core_t> &core, extent_t extent, GLenum format, GLenum channels, const void *data)
{
  auto &gl = *core;
  auto made = std::make_shared<texture_object_t>();
  made->core = core;
  made->extent = extent;
  gl.GenTextures(1, &made->name);
  gl.ActiveTexture(gl_texture0);
  gl.BindTexture(gl_texture_2d, made->name);
  gl.TexParameteri(gl_texture_2d, gl_texture_min_filter, gl_linear);
  gl.TexParameteri(gl_texture_2d, gl_texture_mag_filter, gl_linear);
  gl.TexParameteri(gl_texture_2d, gl_texture_wrap_s, gl_clamp_to_edge);
  gl.TexParameteri(gl_texture_2d, gl_texture_wrap_t, gl_clamp_to_edge);
  gl.plain_unpack();
  gl.TexImage2D(gl_texture_2d, 0, GLint(format), extent.width, extent.height, 0, channels, gl_unsigned_byte, data);
  if (auto done = gl.check("glTexImage2D"); !done)
    return std::unexpected(done.error());
  return made;
}

// What a target draws into. The picture may be shown by somebody for longer than this lives.
struct canvas_t
{
  std::shared_ptr<core_t> core;
  std::shared_ptr<texture_object_t> picture;
  GLuint samples = 0;
  GLuint depth = 0;         // once it has shown a scene
  GLuint drawn_into = 0;    // the framebuffer of `samples`, and of `depth`
  GLuint resolved_into = 0; // and of `picture`
  bool drawn = false;

  canvas_t() = default;
  canvas_t(const canvas_t &) = delete;
  canvas_t &operator=(const canvas_t &) = delete;
  ~canvas_t()
  {
    if (!core->usable())
      return;
    const GLuint framebuffers[] = {drawn_into, resolved_into};
    core->DeleteFramebuffers(2, framebuffers);
    const GLuint renderbuffers[] = {samples, depth};
    core->DeleteRenderbuffers(2, renderbuffers);
  }
};

// What a program and a vertex array are for: draw_type_t, and then scene_type_t.
enum class shape_t : std::uint8_t
{
  fill,
  line,
  glyph,
  ground,
  solid,
  point,
};
constexpr std::size_t shapes = 6;

struct stored_t
{
  GLuint name = 0;        // 0 for a transient, which is in the frame's own buffer
  std::size_t offset = 0; // there
  std::size_t size = 0;
};

class gl_impl_t final : public gl_device_t
{
public:
  explicit gl_impl_t(std::shared_ptr<core_t> core)
    : _core(std::move(core))
    , _gl(*_core)
  {
  }

  ~gl_impl_t() override
  {
    if (!_gl.usable())
      return;
    // What was destroyed while the GPU still reads it is GL's to keep, here as in destroy().
    for (const auto &[id, buffer] : _buffers)
    {
      if (buffer.name)
        _gl.DeleteBuffers(1, &buffer.name);
    }
    for (const auto fence : _fences)
    {
      if (fence)
        _gl.DeleteSync(fence);
    }
    _gl.DeleteBuffers(1, &_stream);
    _gl.DeleteSamplers(1, &_sampler);
    _gl.DeleteVertexArrays(shapes, _vertex_arrays);
    for (const auto program : _programs)
      _gl.DeleteProgram(program);
  }

  result_t<void> open()
  {
    const std::pair<const char *, const char *> sources[] = {
      {shaders::fill_vertex_glsl, shaders::fill_fragment_glsl},     {shaders::line_vertex_glsl, shaders::line_fragment_glsl},   {shaders::glyph_vertex_glsl, shaders::glyph_fragment_glsl},
      {shaders::ground_vertex_glsl, shaders::ground_fragment_glsl}, {shaders::solid_vertex_glsl, shaders::solid_fragment_glsl}, {shaders::point_vertex_glsl, shaders::point_fragment_glsl},
    };
    for (std::size_t i = 0; i < shapes; ++i)
    {
      if (auto made = make_program(_programs[i], sources[i].first, sources[i].second); !made)
        return made;
    }
    _gl.GenBuffers(1, &_stream);
    // For the pictures on the ground, whose own parameters belong to whoever else shows them too.
    _gl.GenSamplers(1, &_sampler);
    _gl.SamplerParameteri(_sampler, gl_texture_min_filter, gl_linear);
    _gl.SamplerParameteri(_sampler, gl_texture_mag_filter, gl_linear);
    _gl.SamplerParameteri(_sampler, gl_texture_wrap_s, gl_clamp_to_edge);
    _gl.SamplerParameteri(_sampler, gl_texture_wrap_t, gl_clamp_to_edge);
    _gl.GenVertexArrays(shapes, _vertex_arrays);
    constexpr GLuint attributes[] = {1, 2, 5, 3, 3, 3};
    for (std::size_t i = 0; i < shapes; ++i)
    {
      const auto shape = shape_t(i);
      const bool instances = shape == shape_t::line || shape == shape_t::glyph || shape == shape_t::point;
      _gl.BindVertexArray(_vertex_arrays[i]);
      for (GLuint each = 0; each < attributes[i]; ++each)
      {
        _gl.EnableVertexAttribArray(each);
        _gl.VertexAttribDivisor(each, instances ? 1 : 0);
      }
    }
    return _gl.check("making the GL pipelines");
  }

  [[nodiscard]] std::string name() const override
  {
    return _gl.name;
  }

  result_t<buffer_t> create_buffer(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    if (auto ready = begin(); !ready)
      return std::unexpected(ready.error());
    stored_t stored{.size = data.size()};
    _gl.GenBuffers(1, &stored.name);
    // Not as an index buffer: that binding is part of whatever vertex array is bound.
    _gl.BindBuffer(gl_array_buffer, stored.name);
    _gl.BufferData(gl_array_buffer, GLsizeiptr(data.size()), data.data(), gl_static_draw);
    if (auto done = _gl.check("glBufferData"); !done)
    {
      _gl.DeleteBuffers(1, &stored.name);
      return std::unexpected(done.error());
    }
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, stored);
    _buffer_bytes += stored.size;
    ++_allocations;
    return buffer_t{id};
  }

  result_t<buffer_t> create_transient(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, stored_t{.offset = stage(data, 16), .size = data.size()});
    _transients.push_back(id);
    return buffer_t{id};
  }

  void destroy(buffer_t buffer) override
  {
    const auto it = _buffers.find(buffer.id);
    if (it == _buffers.end() || !it->second.name)
      return;
    _buffer_bytes -= it->second.size;
    --_allocations;
    if (_gl.usable())
      _gl.DeleteBuffers(1, &it->second.name);
    _buffers.erase(it);
  }

  result_t<texture_t> create_texture(extent_t extent) override
  {
    if (extent.width <= 0 || extent.height <= 0)
      return std::unexpected("a texture with no size");
    if (auto ready = begin(); !ready)
      return std::unexpected(ready.error());
    const std::vector<std::uint8_t> zeros(std::size_t(extent.width) * std::size_t(extent.height));
    auto made = make_texture(_core, extent, gl_r8, gl_red, zeros.data());
    if (!made)
      return std::unexpected(made.error());
    const std::uint32_t id = ++_last_id;
    _textures.emplace(id, std::move(*made));
    return texture_t{id};
  }

  result_t<void> update(texture_t texture, region_t region, std::span<const std::uint8_t> data) override
  {
    const auto it = _textures.find(texture.id);
    if (it == _textures.end())
      return std::unexpected("no such texture");
    const auto extent = it->second->extent;
    if (region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0 || region.x + region.width > extent.width || region.y + region.height > extent.height ||
        data.size() != std::size_t(region.width) * std::size_t(region.height))
      return std::unexpected("a texture update that does not fit");
    if (auto ready = begin(); !ready)
      return ready;
    _gl.ActiveTexture(gl_texture0);
    _gl.BindTexture(gl_texture_2d, it->second->name);
    _gl.plain_unpack();
    _gl.TexSubImage2D(gl_texture_2d, 0, region.x, region.y, region.width, region.height, gl_red, gl_unsigned_byte, data.data());
    return _gl.check("glTexSubImage2D");
  }

  void destroy(texture_t texture) override
  {
    _textures.erase(texture.id);
  }

  result_t<target_t> create_target(extent_t extent) override
  {
    if (extent.width <= 0 || extent.height <= 0)
      return std::unexpected("a target with no size");
    if (auto ready = begin(); !ready)
      return std::unexpected(ready.error());
    auto picture = make_texture(_core, extent, target_format, gl_rgba, nullptr);
    if (!picture)
      return std::unexpected(picture.error());
    auto canvas = std::make_shared<canvas_t>();
    canvas->core = _core;
    canvas->picture = std::move(*picture);
    _gl.GenRenderbuffers(1, &canvas->samples);
    _gl.BindRenderbuffer(gl_renderbuffer, canvas->samples);
    _gl.RenderbufferStorageMultisample(gl_renderbuffer, target_samples, target_format, extent.width, extent.height);
    if (auto done = _gl.check("glRenderbufferStorageMultisample"); !done)
      return std::unexpected(done.error());
    _gl.GenFramebuffers(1, &canvas->drawn_into);
    _gl.BindFramebuffer(gl_framebuffer, canvas->drawn_into);
    _gl.FramebufferRenderbuffer(gl_framebuffer, gl_color_attachment0, gl_renderbuffer, canvas->samples);
    const auto first = _gl.CheckFramebufferStatus(gl_framebuffer);
    _gl.GenFramebuffers(1, &canvas->resolved_into);
    _gl.BindFramebuffer(gl_framebuffer, canvas->resolved_into);
    _gl.FramebufferTexture2D(gl_framebuffer, gl_color_attachment0, gl_texture_2d, canvas->picture->name, 0);
    const auto second = _gl.CheckFramebufferStatus(gl_framebuffer);
    if (first != gl_framebuffer_complete || second != gl_framebuffer_complete)
      return std::unexpected("OpenGL cannot draw into a target: framebuffer status " + std::to_string(first != gl_framebuffer_complete ? first : second));
    const std::uint32_t id = ++_last_id;
    _canvases.emplace(id, std::move(canvas));
    return target_t{id};
  }

  void destroy(target_t target) override
  {
    _canvases.erase(target.id);
  }

  [[nodiscard]] gl_view_t view(target_t target) const override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return {};
    const auto &picture = it->second->picture;
    return {.name = picture->name, .internal_format = target_format, .keep = picture};
  }

  result_t<void> render(target_t target, const std::array<float, 4> &background, std::span<const scene_draw_t> scene, std::span<const draw_t> draws) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return std::unexpected("no such target");
    if (auto ready = begin(); !ready)
      return ready;
    auto &canvas = *it->second;
    const auto extent = canvas.picture->extent;
    if (!scene.empty())
    {
      if (auto made = prepare(canvas, scene); !made)
        return made;
    }

    // The constants of every draw go after the transients, and all of it to the GPU in one call, into
    // a new store: the last frame's stays with the GPU until it is through with it.
    std::string wrong;
    _steps.clear();
    for (const auto &part : scene)
    {
      if (part.count == 0)
        continue;
      auto step = resolve(part);
      if (!step)
      {
        wrong = step.error();
        break;
      }
      step->constants = stage(std::as_bytes(std::span(&part.constants, 1)), std::size_t(_gl.uniform_alignment));
      _steps.push_back(*step);
    }
    const std::size_t parts = _steps.size();
    for (const auto &draw : draws)
    {
      if (!wrong.empty())
        break;
      if (draw.count == 0)
        continue;
      auto step = resolve(draw);
      if (!step)
      {
        wrong = step.error();
        break;
      }
      auto constants = draw.constants;
      constants.target[0] = float(extent.width);
      constants.target[1] = float(extent.height);
      step->constants = stage(std::as_bytes(std::span(&constants, 1)), std::size_t(_gl.uniform_alignment));
      _steps.push_back(*step);
    }
    _gl.BindBuffer(gl_array_buffer, _stream);
    if (!_staged.empty())
      _gl.BufferData(gl_array_buffer, GLsizeiptr(_staged.size()), _staged.data(), gl_stream_draw);

    set_state(extent);
    _gl.BindFramebuffer(gl_framebuffer, canvas.drawn_into);
    const auto linear = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
    _gl.ClearColor(linear(background[0]) * background[3], linear(background[1]) * background[3], linear(background[2]) * background[3], background[3]);
    _gl.Clear(gl_color_buffer_bit);
    if (!scene.empty())
      draw_scene(std::span(_steps).first(parts));
    draw_steps(std::span(_steps).subspan(parts));
    // With GL_FRAMEBUFFER_SRGB still on, so that the samples are averaged as light.
    _gl.BindFramebuffer(gl_read_framebuffer, canvas.drawn_into);
    _gl.BindFramebuffer(gl_draw_framebuffer, canvas.resolved_into);
    _gl.BlitFramebuffer(0, 0, extent.width, extent.height, 0, 0, extent.width, extent.height, gl_color_buffer_bit, GLenum(gl_nearest));
    _gl.BindFramebuffer(gl_framebuffer, 0);
    canvas.drawn = true;

    for (const auto id : _transients)
      _buffers.erase(id);
    _transients.clear();
    _staged.clear();
    if (auto done = _gl.check("drawing the map"); !done)
      return done;
    if (auto done = pace(); !done)
      return done;
    if (!wrong.empty())
      return std::unexpected(wrong);
    return {};
  }

  result_t<std::vector<std::uint8_t>> read(target_t target) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end() || !it->second->drawn)
      return std::unexpected("a target nothing was drawn into");
    if (auto ready = begin(); !ready)
      return std::unexpected(ready.error());
    const auto extent = it->second->picture->extent;
    std::vector<std::uint8_t> out(std::size_t(extent.width) * std::size_t(extent.height) * 4);
    _gl.BindFramebuffer(gl_read_framebuffer, it->second->resolved_into);
    _gl.Disable(gl_framebuffer_srgb);
    _gl.BindBuffer(gl_pixel_pack_buffer, 0);
    _gl.PixelStorei(gl_pack_swap_bytes, 0);
    _gl.PixelStorei(gl_pack_alignment, 1);
    _gl.PixelStorei(gl_pack_row_length, 0);
    _gl.PixelStorei(gl_pack_skip_rows, 0);
    _gl.PixelStorei(gl_pack_skip_pixels, 0);
    // GL's first row is the picture's top one, since the shaders do not turn y over.
    _gl.ReadPixels(0, 0, extent.width, extent.height, gl_rgba, gl_unsigned_byte, out.data());
    _gl.BindFramebuffer(gl_read_framebuffer, 0);
    if (auto done = _gl.check("glReadPixels"); !done)
      return std::unexpected(done.error());
    return out;
  }

  [[nodiscard]] stats_t stats() const override
  {
    return {.buffer_bytes = _buffer_bytes, .buffers = std::uint32_t(_buffers.size()), .memory_blocks = _allocations};
  }

private:
  // A draw, or part of a scene, with its handles looked up.
  struct step_t
  {
    shape_t shape = shape_t::fill;
    GLuint vertices = 0;
    std::size_t vertices_at = 0;
    GLuint indices = 0; // 0 for instances
    std::size_t indices_at = 0;
    GLuint texture = 0;
    GLsizei count = 0;
    std::size_t constants = 0;
  };

  [[nodiscard]] result_t<void> begin() const
  {
    if (!_gl.usable())
      return std::unexpected("the GL context is not current");
    _gl.forget_errors();
    return {};
  }

  // Where `data` will be in the frame's buffer.
  std::size_t stage(std::span<const std::byte> data, std::size_t alignment)
  {
    const std::size_t at = (_staged.size() + alignment - 1) / alignment * alignment;
    _staged.resize(at + data.size());
    std::memcpy(_staged.data() + at, data.data(), data.size());
    return at;
  }

  // What a target needs to show a scene.
  result_t<void> prepare(canvas_t &canvas, std::span<const scene_draw_t> scene) const
  {
    for (const auto &part : scene)
    {
      if (part.type != scene_type_t::ground)
        continue;
      const auto it = _canvases.find(part.picture.id);
      if (it == _canvases.end() || !it->second->drawn || it->second.get() == &canvas)
        return std::unexpected("ground with no picture");
    }
    if (canvas.depth)
      return {};
    const auto extent = canvas.picture->extent;
    GLuint depth = 0;
    _gl.GenRenderbuffers(1, &depth);
    _gl.BindRenderbuffer(gl_renderbuffer, depth);
    _gl.RenderbufferStorageMultisample(gl_renderbuffer, target_samples, gl_depth_component32f, extent.width, extent.height);
    auto made = _gl.check("glRenderbufferStorageMultisample");
    if (made)
    {
      _gl.BindFramebuffer(gl_framebuffer, canvas.drawn_into);
      _gl.FramebufferRenderbuffer(gl_framebuffer, gl_depth_attachment, gl_renderbuffer, depth);
      if (const auto status = _gl.CheckFramebufferStatus(gl_framebuffer); status != gl_framebuffer_complete)
        made = std::unexpected("OpenGL cannot draw a scene into a target: framebuffer status " + std::to_string(status));
    }
    if (made)
      canvas.depth = depth;
    else
      _gl.DeleteRenderbuffers(1, &depth); // which takes it off the framebuffer that is bound
    return made;
  }

  [[nodiscard]] GLuint name_of(const stored_t &stored) const
  {
    return stored.name ? stored.name : _stream;
  }

  [[nodiscard]] result_t<step_t> resolve(const scene_draw_t &part) const
  {
    const auto vertices = _buffers.find(part.vertices.id);
    if (vertices == _buffers.end())
      return std::unexpected("part of a scene from a buffer that is not there");
    step_t step{.shape = shape_t(std::size_t(shape_t::ground) + std::size_t(part.type)), .vertices = name_of(vertices->second), .vertices_at = vertices->second.offset, .count = GLsizei(part.count)};
    if (part.type == scene_type_t::point)
    {
      step.vertices_at += sizeof(solid_vertex_t) * part.first;
      return step;
    }
    const auto indices = _buffers.find(part.indices.id);
    if (indices == _buffers.end())
      return std::unexpected("part of a scene with no indices");
    step.indices = name_of(indices->second);
    step.indices_at = indices->second.offset + sizeof(std::uint32_t) * part.first;
    if (part.type == scene_type_t::ground)
      step.texture = _canvases.find(part.picture.id)->second->picture->name;
    return step;
  }

  [[nodiscard]] result_t<step_t> resolve(const draw_t &draw) const
  {
    const auto vertices = _buffers.find(draw.vertices.id);
    if (vertices == _buffers.end())
      return std::unexpected("a draw from a buffer that is not there");
    step_t step{.shape = shape_t(draw.type), .vertices = name_of(vertices->second), .vertices_at = vertices->second.offset, .count = GLsizei(draw.count)};
    switch (draw.type)
    {
    case draw_type_t::fill: {
      const auto indices = _buffers.find(draw.indices.id);
      if (indices == _buffers.end())
        return std::unexpected("a fill with no indices");
      step.indices = name_of(indices->second);
      step.indices_at = indices->second.offset + sizeof(std::uint32_t) * draw.first;
      break;
    }
    case draw_type_t::line:
      // GL 4.1 has no base instance, so the first one is where the attributes start.
      step.vertices_at += sizeof(line_segment_t) * draw.first;
      break;
    case draw_type_t::glyph: {
      step.vertices_at += sizeof(glyph_t) * draw.first;
      const auto texture = _textures.find(draw.texture.id);
      if (texture == _textures.end())
        return std::unexpected("glyphs with no texture");
      step.texture = texture->second->name;
      break;
    }
    }
    return step;
  }

  // Everything a draw depends on that somebody else in the context may have changed.
  void set_state(extent_t extent) const
  {
    for (const auto off : {gl_depth_test, gl_stencil_test, gl_cull_face, gl_scissor_test, gl_rasterizer_discard, gl_dither, gl_color_logic_op, gl_primitive_restart, gl_sample_alpha_to_coverage, gl_sample_alpha_to_one,
                           gl_sample_coverage, gl_sample_mask, gl_sample_shading})
      _gl.Disable(off);
    _gl.Enable(gl_multisample);
    _gl.Enable(gl_framebuffer_srgb);
    // Colour is premultiplied and linear; the sRGB format encodes it.
    _gl.Enable(gl_blend);
    _gl.BlendEquation(gl_func_add);
    _gl.BlendFunc(gl_one, gl_one_minus_src_alpha);
    _gl.ColorMask(1, 1, 1, 1);
    _gl.PolygonMode(gl_front_and_back, gl_fill);
    _gl.Viewport(0, 0, extent.width, extent.height);
    _gl.ActiveTexture(gl_texture0);
    _gl.BindSampler(0, 0);
  }

  // Leaves no depth to what is drawn over it.
  void draw_scene(std::span<const step_t> parts) const
  {
    for (const auto off : {gl_polygon_offset_fill, gl_depth_clamp})
      _gl.Disable(off);
    if (_gl.ClipControl)
      _gl.ClipControl(gl_lower_left, gl_negative_one_to_one);
    _gl.DepthRangef(0, 1);
    _gl.DepthMask(1);
    _gl.ClearDepthf(1);
    _gl.Clear(gl_depth_buffer_bit);
    _gl.DepthFunc(gl_lequal);
    _gl.Enable(gl_depth_test);
    _gl.BindSampler(0, _sampler);
    draw_steps(parts);
    _gl.BindSampler(0, 0);
    _gl.Disable(gl_depth_test);
  }

  void draw_steps(std::span<const step_t> steps) const
  {
    step_t bound;
    bool first = true;
    for (const auto &step : steps)
    {
      const bool other = first || step.shape != bound.shape;
      if (other)
      {
        _gl.UseProgram(_programs[std::size_t(step.shape)]);
        _gl.BindVertexArray(_vertex_arrays[std::size_t(step.shape)]);
      }
      if (other || step.vertices != bound.vertices || step.vertices_at != bound.vertices_at)
        point_attributes(step);
      _gl.BindBufferRange(gl_uniform_buffer, 0, _stream, GLintptr(step.constants), GLsizeiptr(sizeof(constants_t)));
      if (step.texture && (other || step.texture != bound.texture))
        _gl.BindTexture(gl_texture_2d, step.texture);
      if (step.indices)
      {
        if (other || step.indices != bound.indices)
          _gl.BindBuffer(gl_element_array_buffer, step.indices);
        _gl.DrawElements(gl_triangles, step.count, gl_unsigned_int, at(step.indices_at));
      }
      else
      {
        _gl.DrawArraysInstanced(gl_triangles, 0, 6, step.count);
      }
      bound = step;
      first = false;
    }
    // Nobody else's index buffer ends up in one of these.
    _gl.BindVertexArray(0);
  }

  static const void *at(std::size_t offset)
  {
    return reinterpret_cast<const void *>(offset);
  }

  void point_attributes(const step_t &step) const
  {
    const auto from = step.vertices_at;
    _gl.BindBuffer(gl_array_buffer, step.vertices);
    switch (step.shape)
    {
    case shape_t::fill:
      _gl.VertexAttribIPointer(0, 2, gl_short, sizeof(fill_vertex_t), at(from));
      break;
    case shape_t::line:
      _gl.VertexAttribIPointer(0, 4, gl_short, sizeof(line_segment_t), at(from));
      _gl.VertexAttribPointer(1, 1, gl_float, 0, sizeof(line_segment_t), at(from + offsetof(line_segment_t, along)));
      break;
    case shape_t::glyph:
      _gl.VertexAttribPointer(0, 4, gl_float, 0, sizeof(glyph_t), at(from));
      _gl.VertexAttribPointer(1, 4, gl_float, 0, sizeof(glyph_t), at(from + offsetof(glyph_t, box)));
      _gl.VertexAttribIPointer(2, 4, gl_unsigned_short, sizeof(glyph_t), at(from + offsetof(glyph_t, texels)));
      _gl.VertexAttribPointer(3, 4, gl_unsigned_byte, 1, sizeof(glyph_t), at(from + offsetof(glyph_t, color)));
      _gl.VertexAttribPointer(4, 1, gl_float, 0, sizeof(glyph_t), at(from + offsetof(glyph_t, grow)));
      break;
    case shape_t::ground:
    case shape_t::solid:
    case shape_t::point:
      _gl.VertexAttribIPointer(0, 2, gl_short, sizeof(solid_vertex_t), at(from));
      _gl.VertexAttribPointer(1, 1, gl_float, 0, sizeof(solid_vertex_t), at(from + offsetof(solid_vertex_t, z)));
      _gl.VertexAttribPointer(2, 4, gl_unsigned_byte, 1, sizeof(solid_vertex_t), at(from + offsetof(solid_vertex_t, look)));
      break;
    }
  }

  // Waits for the oldest frame still in flight, so that a program that shows nothing, and so is held up by no
  // display, cannot get ahead of the GPU without end and leave everything it destroyed waiting.
  result_t<void> pace()
  {
    auto &fence = _fences[_frame];
    _frame = (_frame + 1) % frames_in_flight;
    fence = _gl.FenceSync(gl_sync_gpu_commands_complete, 0);
    if (_gl.own)
      _gl.Flush();
    auto &oldest = _fences[_frame];
    if (!oldest)
      return {};
    GLenum waited = gl_timeout_expired;
    while (waited == gl_timeout_expired)
      waited = _gl.ClientWaitSync(oldest, gl_sync_flush_commands_bit, 1'000'000'000);
    _gl.DeleteSync(oldest);
    oldest = nullptr;
    return waited == gl_wait_failed ? _gl.check("glClientWaitSync") : result_t<void>{};
  }

  result_t<void> make_program(GLuint &program, const char *vertex, const char *fragment)
  {
    char log[2048] = "";
    program = _gl.CreateProgram();
    for (const auto &[stage, source] : {std::pair{gl_vertex_shader, vertex}, std::pair{gl_fragment_shader, fragment}})
    {
      const GLuint shader = _gl.CreateShader(stage);
      _gl.ShaderSource(shader, 1, &source, nullptr);
      _gl.CompileShader(shader);
      GLint compiled = 0;
      _gl.GetShaderiv(shader, gl_compile_status, &compiled);
      if (!compiled)
        _gl.GetShaderInfoLog(shader, sizeof(log), nullptr, log);
      _gl.AttachShader(program, shader);
      _gl.DeleteShader(shader);
      if (!compiled)
        return std::unexpected(std::string("a GL shader does not compile: ") + log);
    }
    _gl.LinkProgram(program);
    GLint linked = 0;
    _gl.GetProgramiv(program, gl_link_status, &linked);
    if (!linked)
    {
      _gl.GetProgramInfoLog(program, sizeof(log), nullptr, log);
      return std::unexpected(std::string("a GL program does not link: ") + log);
    }
    const GLuint block = _gl.GetUniformBlockIndex(program, "block_Constants_0");
    if (block == gl_invalid_index)
      return std::unexpected("a GL program has no constants");
    _gl.UniformBlockBinding(program, block, 0);
    if (const GLint glyphs = _gl.GetUniformLocation(program, "glyphs_0"); glyphs >= 0)
    {
      _gl.UseProgram(program);
      _gl.Uniform1i(glyphs, 0);
    }
    return {};
  }

  std::shared_ptr<core_t> _core;
  core_t &_gl;

  std::uint32_t _last_id = 0;
  std::unordered_map<std::uint32_t, stored_t> _buffers;
  std::unordered_map<std::uint32_t, std::shared_ptr<texture_object_t>> _textures;
  std::unordered_map<std::uint32_t, std::shared_ptr<canvas_t>> _canvases;
  std::uint64_t _buffer_bytes = 0;
  std::uint32_t _allocations = 0;

  // What the next frame reads and no other: its transients, then the constants of its draws.
  std::vector<std::byte> _staged;
  std::vector<std::uint32_t> _transients;
  std::vector<step_t> _steps;
  GLuint _stream = 0;

  GLsync _fences[frames_in_flight]{};
  std::size_t _frame = 0;

  // By shape_t.
  GLuint _programs[shapes]{};
  GLuint _vertex_arrays[shapes]{};
  GLuint _sampler = 0;
};

result_t<std::unique_ptr<gl_device_t>> open_on(std::shared_ptr<core_t> core, const gl_get_proc_t &get_proc)
{
  if (auto loaded = core->load(get_proc); !loaded)
    return std::unexpected(loaded.error());
  auto device = std::make_unique<gl_impl_t>(std::move(core));
  if (auto opened = device->open(); !opened)
    return std::unexpected(opened.error());
  return device;
}
} // namespace

result_t<std::unique_ptr<gl_device_t>> create_gl_device(gl_get_proc_t get_proc)
{
  if (!get_proc)
    return std::unexpected("no way to find the functions of OpenGL");
  auto core = std::make_shared<core_t>();
  core->lent = current_context();
  return open_on(std::move(core), get_proc);
}

result_t<std::unique_ptr<gl_device_t>> create_gl_device()
{
  auto own = std::make_unique<own_context_t>();
  if (auto opened = own->open(); !opened)
    return std::unexpected(opened.error());
  if (!own->make_current())
    return std::unexpected("the GL context cannot be made current");
  auto core = std::make_shared<core_t>();
  core->own = std::move(own);
  return open_on(std::move(core), own_context_t::get_proc);
}
} // namespace tessera::gpu
