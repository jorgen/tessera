#include "tessera/gpu/webgpu.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <utility>

#include <webgpu/webgpu.h>

#include "shaders/map_wgsl.h"

// WebGPU in a browser: webgpu.h is emdawnwebgpu's over navigator.gpu. WebGPU itself keeps what a
// submitted frame uses for as long as it does, and orders what is written to a buffer with the
// frames that read it, so there are no slots or fences here: one buffer for what is made afresh
// each frame and one for the draws' constants are written over from frame to frame.
namespace tessera::gpu
{
namespace
{
constexpr WGPUTextureFormat target_format = WGPUTextureFormat_RGBA8UnormSrgb;
constexpr std::uint32_t target_samples = 4;
constexpr WGPUTextureFormat depth_format = WGPUTextureFormat_Depth32Float; // every device has it
// A dynamic offset is a multiple of this on every device, unless one with a smaller is asked for.
constexpr std::uint64_t constants_stride = 256;

WGPUStringView view_of(const char *text)
{
  return {text, WGPU_STRLEN};
}

std::string text_of(WGPUStringView view)
{
  if (!view.data)
    return {};
  return view.length == WGPU_STRLEN ? std::string(view.data) : std::string(view.data, view.length);
}

// One reference to an object, let go of at its end.
template <typename T, void (*Release)(T)>
class held_t
{
public:
  held_t() = default;
  explicit held_t(T object)
    : _object(object)
  {
  }
  ~held_t()
  {
    if (_object)
      Release(_object);
  }
  held_t(held_t &&other) noexcept
    : _object(std::exchange(other._object, nullptr))
  {
  }
  held_t &operator=(held_t &&other) noexcept
  {
    std::swap(_object, other._object);
    return *this;
  }
  [[nodiscard]] T get() const noexcept
  {
    return _object;
  }
  explicit operator bool() const noexcept
  {
    return _object != nullptr;
  }

private:
  T _object = nullptr;
};

using instance_t = held_t<WGPUInstance, wgpuInstanceRelease>;
using adapter_t = held_t<WGPUAdapter, wgpuAdapterRelease>;
using gpu_device_t = held_t<WGPUDevice, wgpuDeviceRelease>;
using queue_t = held_t<WGPUQueue, wgpuQueueRelease>;
using gpu_buffer_t = held_t<WGPUBuffer, wgpuBufferRelease>;
using image_t = held_t<WGPUTexture, wgpuTextureRelease>;
using image_view_t = held_t<WGPUTextureView, wgpuTextureViewRelease>;
using sampler_t = held_t<WGPUSampler, wgpuSamplerRelease>;
using group_layout_t = held_t<WGPUBindGroupLayout, wgpuBindGroupLayoutRelease>;
using group_t = held_t<WGPUBindGroup, wgpuBindGroupRelease>;
using layout_t = held_t<WGPUPipelineLayout, wgpuPipelineLayoutRelease>;
using pipeline_t = held_t<WGPURenderPipeline, wgpuRenderPipelineRelease>;
using module_t = held_t<WGPUShaderModule, wgpuShaderModuleRelease>;

struct core_t
{
  instance_t instance;
  adapter_t adapter;
  gpu_device_t device;
};

struct stored_t
{
  WGPUBuffer buffer = nullptr;
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
  gpu_buffer_t own; // empty for a transient one, which is a part of _arena
};

struct glyph_texture_t
{
  image_t image;
  image_view_t view;
  extent_t extent;
  group_t group; // with the constants' buffer, so made again when that is
};

struct canvas_t
{
  image_t samples;
  image_view_t samples_view;
  image_t picture;
  image_view_t picture_view;
  // Once it has shown a scene.
  image_t depth;
  image_view_t depth_view;
  // Once a scene has shown it: `picture`, for a shader. With the constants' buffer, as a glyph's.
  group_t group;
  extent_t extent;
  bool drawn = false;
};

// What a pipeline does with a pass's depth. One is only good for passes that have it, or have not.
enum class depth_t : std::uint8_t
{
  none,
  ignored,
  tested,
};

class webgpu_impl_t final : public webgpu_device_t
{
public:
  explicit webgpu_impl_t(core_t core)
    : _core(std::move(core))
    , _device(_core.device.get())
    , _queue(wgpuDeviceGetQueue(_device))
  {
  }

  result_t<void> open()
  {
    if (lost())
      return std::unexpected("the WebGPU device was lost");
    WGPUAdapterInfo info{};
    if (wgpuAdapterGetInfo(_core.adapter.get(), &info) == WGPUStatus_Success)
    {
      _name = text_of(info.description);
      if (_name.empty())
        _name = text_of(info.vendor) + " " + text_of(info.architecture);
      wgpuAdapterInfoFreeMembers(info);
    }
    WGPULimits limits = WGPU_LIMITS_INIT;
    if (wgpuDeviceGetLimits(_device, &limits) == WGPUStatus_Success)
      _side_most = int(limits.maxTextureDimension2D);
    if (auto made = make_pipelines(); !made)
      return made;
    // Every draw has the same bindings, so a fill is given a texture too.
    auto blank = make_glyph_texture({1, 1});
    if (!blank)
      return std::unexpected(blank.error());
    _blank = std::move(*blank);
    return {};
  }

  [[nodiscard]] std::string name() const override
  {
    return "webgpu: " + _name;
  }

  [[nodiscard]] webgpu_handles_t handles() const override
  {
    return {.instance = _core.instance.get(), .adapter = _core.adapter.get(), .device = _device};
  }

  result_t<buffer_t> create_buffer(buffer_kind_t kind, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    const auto usage = kind == buffer_kind_t::index ? WGPUBufferUsage_Index : WGPUBufferUsage_Vertex;
    stored_t stored;
    stored.own = make_buffer(usage, whole_words(data.size()));
    if (!stored.own)
      return std::unexpected("no memory for a buffer");
    stored.buffer = stored.own.get();
    stored.size = data.size();
    write(stored.buffer, 0, data);
    _buffer_bytes += stored.size;
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, std::move(stored));
    return buffer_t{id};
  }

  result_t<buffer_t> create_transient(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    const std::uint64_t size = whole_words(data.size());
    if (_arena_used + size > _arena_size)
    {
      // What is in the old one already is drawn from it this frame.
      if (_arena)
        _spent.push_back(std::move(_arena));
      _arena_size = std::max({std::uint64_t(256) << 10, _arena_size * 2, size});
      _arena = make_buffer(WGPUBufferUsage_Vertex | WGPUBufferUsage_Index, _arena_size);
      _arena_used = 0;
      if (!_arena)
      {
        _arena_size = 0;
        return std::unexpected("no memory for a frame's buffer");
      }
    }
    write(_arena.get(), _arena_used, data);
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, stored_t{.buffer = _arena.get(), .offset = _arena_used, .size = data.size(), .own = {}});
    _transients.push_back(id);
    _arena_used += size;
    return buffer_t{id};
  }

  void destroy(buffer_t buffer) override
  {
    const auto it = _buffers.find(buffer.id);
    if (it == _buffers.end() || !it->second.own)
      return;
    _buffer_bytes -= it->second.size;
    // The memory goes once the frames submitted so far are done, and not when a collector comes by.
    wgpuBufferDestroy(it->second.buffer);
    _buffers.erase(it);
  }

  result_t<texture_t> create_texture(extent_t extent) override
  {
    auto made = make_glyph_texture(extent);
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
    const auto extent = it->second.extent;
    if (region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0 || region.x + region.width > extent.width || region.y + region.height > extent.height ||
        data.size() != std::size_t(region.width) * std::size_t(region.height))
      return std::unexpected("a texture update that does not fit");
    WGPUTexelCopyTextureInfo to{};
    to.texture = it->second.image.get();
    to.origin = {std::uint32_t(region.x), std::uint32_t(region.y), 0};
    to.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferLayout rows{};
    rows.bytesPerRow = std::uint32_t(region.width);
    rows.rowsPerImage = std::uint32_t(region.height);
    const WGPUExtent3D size{std::uint32_t(region.width), std::uint32_t(region.height), 1};
    wgpuQueueWriteTexture(_queue.get(), &to, data.data(), data.size(), &rows, &size);
    return {};
  }

  void destroy(texture_t texture) override
  {
    const auto it = _textures.find(texture.id);
    if (it == _textures.end())
      return;
    wgpuTextureDestroy(it->second.image.get());
    _textures.erase(it);
  }

  result_t<target_t> create_target(extent_t extent) override
  {
    if (extent.width <= 0 || extent.height <= 0)
      return std::unexpected("a target with no size");
    canvas_t canvas;
    canvas.extent = extent;
    auto samples = make_image(extent, target_format, target_samples, WGPUTextureUsage_RenderAttachment);
    if (!samples)
      return std::unexpected(samples.error());
    auto picture = make_image(extent, target_format, 1, WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
    if (!picture)
      return std::unexpected(picture.error());
    canvas.samples = std::move(*samples);
    canvas.samples_view = image_view_t(wgpuTextureCreateView(canvas.samples.get(), nullptr));
    canvas.picture = std::move(*picture);
    canvas.picture_view = image_view_t(wgpuTextureCreateView(canvas.picture.get(), nullptr));
    const std::uint32_t id = ++_last_id;
    _canvases.emplace(id, std::move(canvas));
    return target_t{id};
  }

  void destroy(target_t target) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return;
    // The picture may be shown still, so that one goes when its last view does.
    wgpuTextureDestroy(it->second.samples.get());
    if (it->second.depth)
      wgpuTextureDestroy(it->second.depth.get());
    _canvases.erase(it);
  }

  [[nodiscard]] webgpu_view_t view(target_t target) const override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return {};
    webgpu_view_t out;
    auto *view = it->second.picture_view.get();
    wgpuTextureViewAddRef(view);
    out.texture_view = view;
    out.format = std::uint32_t(target_format);
    out.keep = std::make_shared<const image_view_t>(view);
    return out;
  }

  result_t<void> render(target_t target, const std::array<float, 4> &background, std::span<const scene_draw_t> scene, std::span<const draw_t> draws) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return std::unexpected("no such target");
    if (lost())
      return std::unexpected("the WebGPU device was lost");
    auto &canvas = it->second;
    if (auto made = scene.empty() ? result_t<void>() : prepare(canvas, scene); !made)
      return made;
    if (auto sent = send_constants(canvas.extent, scene, draws); !sent)
      return sent;

    const auto linear = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
    WGPURenderPassColorAttachment attachment{};
    attachment.view = canvas.samples_view.get();
    attachment.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
    attachment.resolveTarget = canvas.picture_view.get();
    attachment.loadOp = WGPULoadOp_Clear;
    attachment.storeOp = WGPUStoreOp_Discard;
    attachment.clearValue = {linear(background[0]) * background[3], linear(background[1]) * background[3], linear(background[2]) * background[3], background[3]};
    WGPURenderPassDescriptor info{};
    info.colorAttachmentCount = 1;
    info.colorAttachments = &attachment;
    WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    depth.view = canvas.depth_view.get();
    depth.depthLoadOp = WGPULoadOp_Clear;
    depth.depthStoreOp = WGPUStoreOp_Discard;
    depth.depthClearValue = 1;
    if (!scene.empty())
      info.depthStencilAttachment = &depth;
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(_device, nullptr);
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &info);
    auto recorded = record_scene(pass, scene);
    if (recorded)
      recorded = record(pass, scene.empty() ? _pipelines : _over_pipelines, scene.size(), draws);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
    wgpuCommandEncoderRelease(encoder);
    wgpuQueueSubmit(_queue.get(), 1, &commands);
    wgpuCommandBufferRelease(commands);
    canvas.drawn = true;

    // They were for this frame.
    for (const auto id : _transients)
      _buffers.erase(id);
    _transients.clear();
    _arena_used = 0;
    for (const auto &buffer : _spent)
      wgpuBufferDestroy(buffer.get());
    _spent.clear();
    return recorded;
  }

  result_t<std::vector<std::uint8_t>> read(target_t) override
  {
    return std::unexpected("a picture cannot be waited for in a browser");
  }

  [[nodiscard]] stats_t stats() const override
  {
    return {.buffer_bytes = _buffer_bytes, .buffers = std::uint32_t(_buffers.size()), .memory_blocks = 0};
  }

private:
  // Asked rather than listened for, since a device the program made has the program's callback. It
  // waits for nothing. A device that came from outside webgpu.h has no such future.
  [[nodiscard]] bool lost() const
  {
    WGPUFutureWaitInfo gone{};
    gone.future = wgpuDeviceGetLostFuture(_device);
    return gone.future.id != 0 && wgpuInstanceWaitAny(_core.instance.get(), 1, &gone, 0) == WGPUWaitStatus_Success && gone.completed;
  }

  // ---- buffers

  // Buffers are written in words of four bytes.
  static std::uint64_t whole_words(std::size_t size) noexcept
  {
    return (std::uint64_t(size) + 3) & ~std::uint64_t(3);
  }

  gpu_buffer_t make_buffer(WGPUBufferUsage usage, std::uint64_t size)
  {
    WGPUBufferDescriptor info{};
    info.usage = usage | WGPUBufferUsage_CopyDst;
    info.size = size;
    return gpu_buffer_t(wgpuDeviceCreateBuffer(_device, &info));
  }

  void write(WGPUBuffer buffer, std::uint64_t offset, std::span<const std::byte> data)
  {
    const std::size_t whole = data.size() & ~std::size_t(3);
    if (whole > 0)
      wgpuQueueWriteBuffer(_queue.get(), buffer, offset, data.data(), whole);
    if (whole < data.size())
    {
      std::byte rest[4]{};
      std::memcpy(rest, data.data() + whole, data.size() - whole);
      wgpuQueueWriteBuffer(_queue.get(), buffer, offset + whole, rest, sizeof(rest));
    }
  }

  // Every call into the browser costs more than the bytes it takes, so all of them go in one: the
  // scene's first.
  result_t<void> send_constants(extent_t extent, std::span<const scene_draw_t> scene, std::span<const draw_t> draws)
  {
    const std::size_t count = scene.size() + draws.size();
    const std::uint64_t size = std::max<std::uint64_t>(count, 1) * constants_stride;
    if (size > _constants_size)
    {
      std::uint64_t larger = std::max<std::uint64_t>(_constants_size, 256 * constants_stride);
      while (larger < size)
        larger *= 2;
      auto made = make_buffer(WGPUBufferUsage_Uniform, larger);
      if (!made)
        return std::unexpected("no memory for the draws' constants");
      if (_constants)
        wgpuBufferDestroy(_constants.get());
      _constants = std::move(made);
      _constants_size = larger;
      _blank.group = {};
      for (auto &[id, texture] : _textures)
        texture.group = {};
      for (auto &[id, canvas] : _canvases)
        canvas.group = {};
    }
    if (count == 0)
      return {};
    _staged.resize(count * constants_stride);
    auto *to = _staged.data();
    for (const auto &part : scene)
    {
      std::memcpy(to, &part.constants, sizeof(part.constants));
      to += constants_stride;
    }
    for (const auto &draw : draws)
    {
      auto constants = draw.constants;
      constants.target[0] = float(extent.width);
      constants.target[1] = float(extent.height);
      std::memcpy(to, &constants, sizeof(constants));
      to += constants_stride;
    }
    wgpuQueueWriteBuffer(_queue.get(), _constants.get(), 0, _staged.data(), _staged.size());
    return {};
  }

  // ---- scenes

  // What a target needs to show a scene, and that those it shows can be shown.
  result_t<void> prepare(canvas_t &canvas, std::span<const scene_draw_t> scene)
  {
    for (const auto &part : scene)
    {
      if (part.type != scene_type_t::ground)
        continue;
      const auto it = _canvases.find(part.picture.id);
      if (it == _canvases.end() || !it->second.drawn || &it->second == &canvas)
        return std::unexpected("ground with no picture");
    }
    if (!canvas.depth)
    {
      auto depth = make_image(canvas.extent, depth_format, target_samples, WGPUTextureUsage_RenderAttachment);
      if (!depth)
        return std::unexpected(depth.error());
      canvas.depth = std::move(*depth);
      canvas.depth_view = image_view_t(wgpuTextureCreateView(canvas.depth.get(), nullptr));
    }
    if (_scene_pipelines[0])
      return {};
    // Now and not in open(), so that a map with no heights starts as fast as it would without.
    if (auto made = make_flat_pipelines(_over_pipelines, depth_t::ignored); !made)
      return made;
    return make_scene_pipelines();
  }

  result_t<void> record_scene(WGPURenderPassEncoder pass, std::span<const scene_draw_t> scene)
  {
    std::optional<scene_type_t> bound;
    buffer_t vertices;
    buffer_t indices;
    for (std::size_t i = 0; i < scene.size(); ++i)
    {
      const auto &part = scene[i];
      if (part.count == 0)
        continue;
      if (bound != part.type)
      {
        wgpuRenderPassEncoderSetPipeline(pass, _scene_pipelines[std::size_t(part.type)].get());
        bound = part.type;
      }
      if (!part.vertices || vertices != part.vertices)
      {
        const auto it = _buffers.find(part.vertices.id);
        if (it == _buffers.end())
          return std::unexpected("part of a scene from a buffer that is not there");
        wgpuRenderPassEncoderSetVertexBuffer(pass, 0, it->second.buffer, it->second.offset, it->second.size);
        vertices = part.vertices;
      }
      const bool point = part.type == scene_type_t::point;
      if (!point && (!part.indices || indices != part.indices))
      {
        const auto it = _buffers.find(part.indices.id);
        if (it == _buffers.end())
          return std::unexpected("part of a scene with no indices");
        wgpuRenderPassEncoderSetIndexBuffer(pass, it->second.buffer, WGPUIndexFormat_Uint32, it->second.offset, it->second.size);
        indices = part.indices;
      }
      WGPUBindGroup group = nullptr;
      if (part.type == scene_type_t::ground)
      {
        auto &shown = _canvases.find(part.picture.id)->second;
        group = group_of(shown.picture_view, shown.group);
      }
      else
      {
        group = group_of(_blank.view, _blank.group);
      }
      const auto offset = std::uint32_t(i * constants_stride);
      wgpuRenderPassEncoderSetBindGroup(pass, 0, group, 1, &offset);
      if (point)
        wgpuRenderPassEncoderDraw(pass, 6, part.count, 0, part.first);
      else
        wgpuRenderPassEncoderDrawIndexed(pass, part.count, 1, part.first, 0, 0);
    }
    return {};
  }

  // ---- drawing

  // The constants of the first draw are the `before`th.
  result_t<void> record(WGPURenderPassEncoder pass, std::span<const pipeline_t, 3> pipelines, std::size_t before, std::span<const draw_t> draws)
  {
    std::optional<draw_type_t> bound;
    buffer_t vertices;
    buffer_t indices;
    for (std::size_t i = 0; i < draws.size(); ++i)
    {
      const auto &draw = draws[i];
      if (draw.count == 0)
        continue;
      auto *texture = &_blank;
      if (draw.type == draw_type_t::glyph)
      {
        const auto it = _textures.find(draw.texture.id);
        if (it == _textures.end())
          return std::unexpected("glyphs with no texture");
        texture = &it->second;
      }
      if (bound != draw.type)
      {
        wgpuRenderPassEncoderSetPipeline(pass, pipelines[std::size_t(draw.type)].get());
        bound = draw.type;
      }
      if (vertices != draw.vertices)
      {
        const auto it = _buffers.find(draw.vertices.id);
        if (it == _buffers.end())
          return std::unexpected("a draw from a buffer that is not there");
        wgpuRenderPassEncoderSetVertexBuffer(pass, 0, it->second.buffer, it->second.offset, it->second.size);
        vertices = draw.vertices;
      }
      if (draw.type == draw_type_t::fill && indices != draw.indices)
      {
        const auto it = _buffers.find(draw.indices.id);
        if (it == _buffers.end())
          return std::unexpected("a fill with no indices");
        wgpuRenderPassEncoderSetIndexBuffer(pass, it->second.buffer, WGPUIndexFormat_Uint32, it->second.offset, it->second.size);
        indices = draw.indices;
      }
      const auto offset = std::uint32_t((before + i) * constants_stride);
      wgpuRenderPassEncoderSetBindGroup(pass, 0, group_of(texture->view, texture->group), 1, &offset);
      if (draw.type == draw_type_t::fill)
        wgpuRenderPassEncoderDrawIndexed(pass, draw.count, 1, draw.first, 0, 0);
      else
        wgpuRenderPassEncoderDraw(pass, 6, draw.count, 0, draw.first);
    }
    return {};
  }

  // `group`, made if it is not there: `view` and the constants.
  WGPUBindGroup group_of(const image_view_t &view, group_t &group)
  {
    if (!group)
    {
      WGPUBindGroupEntry entries[3]{};
      entries[0].binding = 0;
      entries[0].textureView = view.get();
      entries[1].binding = 1;
      entries[1].sampler = _sampler.get();
      entries[2].binding = 2;
      entries[2].buffer = _constants.get();
      entries[2].size = sizeof(constants_t);
      WGPUBindGroupDescriptor info{};
      info.layout = _group_layout.get();
      info.entryCount = std::size(entries);
      info.entries = entries;
      group = group_t(wgpuDeviceCreateBindGroup(_device, &info));
    }
    return group.get();
  }

  // ---- pictures

  // A picture too large, or no memory for one, is only reported later and to the console, so the
  // size is looked at here.
  result_t<image_t> make_image(extent_t extent, WGPUTextureFormat format, std::uint32_t samples, WGPUTextureUsage usage)
  {
    if (extent.width > _side_most || extent.height > _side_most)
      return std::unexpected("a picture larger than the device can have");
    WGPUTextureDescriptor info{};
    info.usage = usage;
    info.dimension = WGPUTextureDimension_2D;
    info.size = {std::uint32_t(extent.width), std::uint32_t(extent.height), 1};
    info.format = format;
    info.mipLevelCount = 1;
    info.sampleCount = samples;
    image_t image(wgpuDeviceCreateTexture(_device, &info));
    if (!image)
      return std::unexpected("no memory for a picture");
    return image;
  }

  // WebGPU clears it.
  result_t<glyph_texture_t> make_glyph_texture(extent_t extent)
  {
    if (extent.width <= 0 || extent.height <= 0)
      return std::unexpected("a texture with no size");
    auto image = make_image(extent, WGPUTextureFormat_R8Unorm, 1, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
    if (!image)
      return std::unexpected(image.error());
    glyph_texture_t out;
    out.image = std::move(*image);
    out.view = image_view_t(wgpuTextureCreateView(out.image.get(), nullptr));
    out.extent = extent;
    return out;
  }

  // ---- what is made once

  result_t<void> make_pipelines()
  {
    WGPUSamplerDescriptor sampler{};
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = WGPUAddressMode_ClampToEdge;
    sampler.magFilter = sampler.minFilter = WGPUFilterMode_Linear;
    sampler.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    sampler.lodMaxClamp = 32;
    sampler.maxAnisotropy = 1;
    _sampler = sampler_t(wgpuDeviceCreateSampler(_device, &sampler));

    WGPUBindGroupLayoutEntry entries[3]{};
    entries[0].binding = 0;
    entries[0].visibility = WGPUShaderStage_Fragment;
    entries[0].texture.sampleType = WGPUTextureSampleType_Float;
    entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[2].buffer.type = WGPUBufferBindingType_Uniform;
    entries[2].buffer.hasDynamicOffset = true;
    entries[2].buffer.minBindingSize = sizeof(constants_t);
    WGPUBindGroupLayoutDescriptor group{};
    group.entryCount = std::size(entries);
    group.entries = entries;
    _group_layout = group_layout_t(wgpuDeviceCreateBindGroupLayout(_device, &group));
    WGPUBindGroupLayout groups[] = {_group_layout.get()};
    WGPUPipelineLayoutDescriptor layout{};
    layout.bindGroupLayoutCount = 1;
    layout.bindGroupLayouts = groups;
    _layout = layout_t(wgpuDeviceCreatePipelineLayout(_device, &layout));

    WGPUShaderSourceWGSL source{};
    source.chain.sType = WGPUSType_ShaderSourceWGSL;
    source.code = view_of(shaders::map_wgsl);
    WGPUShaderModuleDescriptor compiled{};
    compiled.nextInChain = &source.chain;
    compiled.label = view_of("map.slang");
    _module = module_t(wgpuDeviceCreateShaderModule(_device, &compiled));
    if (!_sampler || !_group_layout || !_layout || !_module)
      return std::unexpected("WebGPU made no pipeline layout");
    return make_flat_pipelines(_pipelines, depth_t::none);
  }

  result_t<void> make_flat_pipelines(std::span<pipeline_t, 3> into, depth_t depth)
  {
    const WGPUVertexAttribute fill[] = {{nullptr, WGPUVertexFormat_Sint16x2, 0, 0}};
    const WGPUVertexAttribute line[] = {
      {nullptr, WGPUVertexFormat_Sint16x4, 0, 0},
      {nullptr, WGPUVertexFormat_Float32, offsetof(line_segment_t, along), 1},
    };
    const WGPUVertexAttribute glyph[] = {
      {nullptr, WGPUVertexFormat_Float32x4, 0, 0},
      {nullptr, WGPUVertexFormat_Float32x4, offsetof(glyph_t, box), 1},
      {nullptr, WGPUVertexFormat_Uint16x4, offsetof(glyph_t, texels), 2},
      {nullptr, WGPUVertexFormat_Unorm8x4, offsetof(glyph_t, color), 3},
      {nullptr, WGPUVertexFormat_Float32, offsetof(glyph_t, grow), 4},
    };
    into[0] = make_pipeline(depth, "fill_vertex", "fill_fragment", WGPUVertexStepMode_Vertex, sizeof(fill_vertex_t), fill);
    into[1] = make_pipeline(depth, "line_vertex", "line_fragment", WGPUVertexStepMode_Instance, sizeof(line_segment_t), line);
    into[2] = make_pipeline(depth, "glyph_vertex", "glyph_fragment", WGPUVertexStepMode_Instance, sizeof(glyph_t), glyph);
    return made(into);
  }

  result_t<void> make_scene_pipelines()
  {
    const WGPUVertexAttribute solid[] = {
      {nullptr, WGPUVertexFormat_Sint16x2, 0, 0},
      {nullptr, WGPUVertexFormat_Float32, offsetof(solid_vertex_t, z), 1},
      {nullptr, WGPUVertexFormat_Unorm8x4, offsetof(solid_vertex_t, look), 2},
    };
    constexpr auto stride = sizeof(solid_vertex_t);
    _scene_pipelines[0] = make_pipeline(depth_t::tested, "ground_vertex", "ground_fragment", WGPUVertexStepMode_Vertex, stride, solid);
    _scene_pipelines[1] = make_pipeline(depth_t::tested, "solid_vertex", "solid_fragment", WGPUVertexStepMode_Vertex, stride, solid);
    _scene_pipelines[2] = make_pipeline(depth_t::tested, "point_vertex", "point_fragment", WGPUVertexStepMode_Instance, stride, solid);
    return made(_scene_pipelines);
  }

  static result_t<void> made(std::span<const pipeline_t, 3> pipelines)
  {
    if (!std::ranges::all_of(pipelines, [](const pipeline_t &pipeline) { return bool(pipeline); }))
      return std::unexpected("WebGPU made no pipeline");
    return {};
  }

  pipeline_t make_pipeline(depth_t depth, const char *vertex, const char *fragment, WGPUVertexStepMode step, std::uint64_t stride, std::span<const WGPUVertexAttribute> attributes)
  {
    WGPUVertexBufferLayout buffer{};
    buffer.stepMode = step;
    buffer.arrayStride = stride;
    buffer.attributeCount = attributes.size();
    buffer.attributes = attributes.data();
    // Colour is premultiplied and linear; the sRGB format encodes it.
    WGPUBlendState blend{};
    blend.color = {WGPUBlendOperation_Add, WGPUBlendFactor_One, WGPUBlendFactor_OneMinusSrcAlpha};
    blend.alpha = blend.color;
    WGPUColorTargetState color{};
    color.format = target_format;
    color.blend = &blend;
    color.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState shading{};
    shading.module = _module.get();
    shading.entryPoint = view_of(fragment);
    shading.targetCount = 1;
    shading.targets = &color;
    WGPURenderPipelineDescriptor info{};
    info.label = view_of(vertex);
    info.layout = _layout.get();
    info.vertex.module = _module.get();
    info.vertex.entryPoint = view_of(vertex);
    info.vertex.bufferCount = 1;
    info.vertex.buffers = &buffer;
    info.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    info.primitive.frontFace = WGPUFrontFace_CCW;
    info.primitive.cullMode = WGPUCullMode_None;
    info.multisample.count = target_samples;
    info.multisample.mask = 0xffffffff;
    info.fragment = &shading;
    WGPUDepthStencilState hiding = WGPU_DEPTH_STENCIL_STATE_INIT;
    hiding.format = depth_format;
    hiding.depthWriteEnabled = depth == depth_t::tested ? WGPUOptionalBool_True : WGPUOptionalBool_False;
    hiding.depthCompare = depth == depth_t::tested ? WGPUCompareFunction_LessEqual : WGPUCompareFunction_Always;
    if (depth != depth_t::none)
      info.depthStencil = &hiding;
    return pipeline_t(wgpuDeviceCreateRenderPipeline(_device, &info));
  }

  core_t _core;
  WGPUDevice _device;
  queue_t _queue;
  std::string _name;
  int _side_most = 8192;

  std::uint32_t _last_id = 0;
  std::unordered_map<std::uint32_t, stored_t> _buffers;
  std::unordered_map<std::uint32_t, glyph_texture_t> _textures;
  std::unordered_map<std::uint32_t, canvas_t> _canvases;
  std::uint64_t _buffer_bytes = 0;

  gpu_buffer_t _arena;
  std::uint64_t _arena_size = 0;
  std::uint64_t _arena_used = 0;
  std::vector<gpu_buffer_t> _spent;
  std::vector<std::uint32_t> _transients;
  gpu_buffer_t _constants;
  std::uint64_t _constants_size = 0;
  std::vector<std::byte> _staged;

  sampler_t _sampler;
  group_layout_t _group_layout;
  layout_t _layout;
  module_t _module;
  // By draw_type_t, on the map alone and over a scene; and by scene_type_t.
  pipeline_t _pipelines[3];
  pipeline_t _over_pipelines[3];
  pipeline_t _scene_pipelines[3];
  glyph_texture_t _blank;
};

result_t<std::unique_ptr<webgpu_device_t>> open_on(core_t core)
{
  auto device = std::make_unique<webgpu_impl_t>(std::move(core));
  if (auto opened = device->open(); !opened)
    return std::unexpected(opened.error());
  return device;
}

// What is asked of the browser, from the first question to the last answer.
struct request_t
{
  core_t core;
  std::function<void(result_t<std::unique_ptr<webgpu_device_t>>)> done;

  static void adapter_came(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void *self, void *)
  {
    std::unique_ptr<request_t> request(static_cast<request_t *>(self));
    if (status != WGPURequestAdapterStatus_Success || !adapter)
      return request->done(std::unexpected("no WebGPU adapter: " + text_of(message)));
    request->core.adapter = adapter_t(adapter);

    WGPUDeviceDescriptor info{};
    info.label = view_of("tessera");
    // A picture may be as large as the adapter can have, which on a large screen is needed.
    WGPULimits has = WGPU_LIMITS_INIT;
    WGPULimits wanted = WGPU_LIMITS_INIT;
    if (wgpuAdapterGetLimits(adapter, &has) == WGPUStatus_Success)
    {
      wanted.maxTextureDimension2D = has.maxTextureDimension2D;
      info.requiredLimits = &wanted;
    }
    info.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const *, WGPUErrorType type, WGPUStringView text, void *, void *)
    { std::fprintf(stderr, "tessera: WebGPU error %d: %s\n", int(type), text_of(text).c_str()); };
    info.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    info.deviceLostCallbackInfo.callback = [](WGPUDevice const *, WGPUDeviceLostReason reason, WGPUStringView text, void *, void *)
    {
      if (reason != WGPUDeviceLostReason_Destroyed && reason != WGPUDeviceLostReason_CallbackCancelled)
        std::fprintf(stderr, "tessera: the WebGPU device was lost (%d): %s\n", int(reason), text_of(text).c_str());
    };
    WGPURequestDeviceCallbackInfo answer{};
    answer.mode = WGPUCallbackMode_AllowSpontaneous;
    answer.callback = &request_t::device_came;
    answer.userdata1 = request.release();
    wgpuAdapterRequestDevice(adapter, &info, answer);
  }

  static void device_came(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void *self, void *)
  {
    std::unique_ptr<request_t> request(static_cast<request_t *>(self));
    if (status != WGPURequestDeviceStatus_Success || !device)
      return request->done(std::unexpected("no WebGPU device: " + text_of(message)));
    request->core.device = gpu_device_t(device);
    request->done(open_on(std::move(request->core)));
  }
};
} // namespace

void request_webgpu_device(std::function<void(result_t<std::unique_ptr<webgpu_device_t>>)> done)
{
  auto request = std::make_unique<request_t>();
  request->done = std::move(done);
  request->core.instance = instance_t(wgpuCreateInstance(nullptr));
  auto *instance = request->core.instance.get();
  if (!instance)
    return request->done(std::unexpected("this browser has no WebGPU"));
  WGPURequestAdapterOptions options{};
  options.featureLevel = WGPUFeatureLevel_Core;
  WGPURequestAdapterCallbackInfo answer{};
  answer.mode = WGPUCallbackMode_AllowSpontaneous;
  answer.callback = &request_t::adapter_came;
  answer.userdata1 = request.release();
  wgpuInstanceRequestAdapter(instance, &options, answer);
}

result_t<std::unique_ptr<webgpu_device_t>> create_webgpu_device(const webgpu_handles_t &shared)
{
  if (!shared.instance || !shared.adapter || !shared.device)
    return std::unexpected("webgpu_handles_t is incomplete");
  core_t core;
  core.instance = instance_t(static_cast<WGPUInstance>(shared.instance));
  core.adapter = adapter_t(static_cast<WGPUAdapter>(shared.adapter));
  core.device = gpu_device_t(static_cast<WGPUDevice>(shared.device));
  wgpuInstanceAddRef(core.instance.get());
  wgpuAdapterAddRef(core.adapter.get());
  wgpuDeviceAddRef(core.device.get());
  return open_on(std::move(core));
}
} // namespace tessera::gpu
