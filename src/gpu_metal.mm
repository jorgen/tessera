#include "tessera/gpu/metal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <utility>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "shaders/map_msl.h"

// Built with ARC: an object lives for as long as something here holds it, and a command buffer holds
// what was encoded into it until the GPU is through. So whatever is destroyed is only let go of.
namespace tessera::gpu
{
namespace
{
constexpr MTLPixelFormat target_format = MTLPixelFormatRGBA8Unorm_sRGB;
constexpr NSUInteger target_samples = 4;
constexpr MTLPixelFormat depth_format = MTLPixelFormatDepth32Float; // every Mac has it
// The shaders have their constants at 0.
constexpr NSUInteger constants_index = 0;
constexpr NSUInteger vertices_index = 1;
constexpr NSUInteger arena_size = 1u << 20;
// The largest side of a texture that every Mac has. Metal does not report a larger one, it stops the
// program.
constexpr int side_most = 16384;

std::unexpected<std::string> failed(const char *what, NSError *error = nil)
{
  std::string out = std::string(what) + " failed";
  if (error)
  {
    if (const char *text = [[error localizedDescription] UTF8String])
      out += std::string(": ") + text;
  }
  return std::unexpected(std::move(out));
}

struct stored_t
{
  id<MTLBuffer> buffer = nil;
  NSUInteger offset = 0; // in `buffer`: a transient shares its arena's
  std::size_t size = 0;
  bool transient = false;
};

struct canvas_t
{
  id<MTLTexture> samples = nil;
  id<MTLTexture> picture = nil;
  id<MTLTexture> depth = nil; // once it has shown a scene
  extent_t extent;
  bool drawn = false;
};

struct slice_t
{
  id<MTLBuffer> buffer = nil;
  NSUInteger offset = 0;
};

// One submission: memory the CPU writes for it, which is written again only once `last` is done.
struct slot_t
{
  id<MTLBuffer> arena = nil;
  NSUInteger used = 0;
  id<MTLCommandBuffer> last = nil;
};

class metal_impl_t final : public metal_device_t
{
public:
  explicit metal_impl_t(id<MTLDevice> device)
    : _device(device)
  {
  }

  result_t<void> open()
  {
    _queue = [_device newCommandQueue];
    if (!_queue)
      return failed("newCommandQueue");
    if (![_device supportsTextureSampleCount:target_samples])
      return std::unexpected("this Metal device has no 4x multisampling");

    MTLCompileOptions *options = [[MTLCompileOptions alloc] init];
    // As exact as the other APIs are. fastMathEnabled = NO is these two, and deprecated in macOS 15.
    if (@available(macOS 15.0, *))
    {
      options.mathMode = MTLMathModeSafe;
      options.mathFloatingPointFunctions = MTLMathFloatingPointFunctionsPrecise;
    }
    else
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      options.fastMathEnabled = NO;
#pragma clang diagnostic pop
    }
    NSError *error = nil;
    _library = [_device newLibraryWithSource:[NSString stringWithUTF8String:shaders::map_msl] options:options error:&error];
    if (!_library)
      return failed("compiling the Metal shaders", error);

    if (auto made = make_flat_pipelines(_pipelines, MTLPixelFormatInvalid); !made)
      return made;

    MTLSamplerDescriptor *sampler = [[MTLSamplerDescriptor alloc] init];
    sampler.minFilter = MTLSamplerMinMagFilterLinear;
    sampler.magFilter = MTLSamplerMinMagFilterLinear;
    sampler.sAddressMode = MTLSamplerAddressModeClampToEdge;
    sampler.tAddressMode = MTLSamplerAddressModeClampToEdge;
    _sampler = [_device newSamplerStateWithDescriptor:sampler];
    if (!_sampler)
      return failed("newSamplerStateWithDescriptor");
    // Every shader has the glyphs' texture among its arguments, whether it reads it or not, and Metal
    // wants something there.
    _blank = make_texture({1, 1}, MTLPixelFormatR8Unorm, MTLTextureUsageShaderRead, 1);
    if (!_blank)
      return failed("newTextureWithDescriptor");
    return {};
  }

  [[nodiscard]] std::string name() const override
  {
    @autoreleasepool
    {
      const char *text = [[_device name] UTF8String];
      return std::string("metal: ") + (text ? text : "?");
    }
  }

  [[nodiscard]] void *handle() const override
  {
    return (__bridge void *)_device;
  }

  result_t<buffer_t> create_buffer(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    @autoreleasepool
    {
      // Metal copies the bytes, and nothing waits. A GPU with memory of its own keeps a copy there of
      // a managed buffer; elsewhere there is one memory.
      const bool managed = ![_device hasUnifiedMemory];
      const MTLResourceOptions options = managed ? MTLResourceStorageModeManaged : MTLResourceStorageModeShared;
      id<MTLBuffer> buffer = [_device newBufferWithBytes:data.data() length:data.size() options:options];
      if (!buffer)
        return failed("newBufferWithBytes");
      if (managed)
        [buffer didModifyRange:NSMakeRange(0, data.size())];
      const std::uint32_t key = ++_last_id;
      _buffers.emplace(key, stored_t{.buffer = buffer, .size = data.size()});
      _buffer_bytes += data.size();
      ++_allocations;
      return buffer_t{key};
    }
  }

  result_t<buffer_t> create_transient(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    @autoreleasepool
    {
      auto staged = stage(data);
      if (!staged)
        return std::unexpected(staged.error());
      const std::uint32_t key = ++_last_id;
      _buffers.emplace(key, stored_t{.buffer = staged->buffer, .offset = staged->offset, .size = data.size(), .transient = true});
      _transients.push_back(key);
      return buffer_t{key};
    }
  }

  void destroy(buffer_t buffer) override
  {
    const auto it = _buffers.find(buffer.id);
    if (it == _buffers.end() || it->second.transient)
      return;
    _buffer_bytes -= it->second.size;
    --_allocations;
    @autoreleasepool
    {
      _buffers.erase(it);
    }
  }

  result_t<texture_t> create_texture(extent_t extent) override
  {
    if (!fits(extent))
      return std::unexpected("a texture of no size, or too large");
    @autoreleasepool
    {
      id<MTLTexture> texture = make_texture(extent, MTLPixelFormatR8Unorm, MTLTextureUsageShaderRead, 1);
      if (!texture)
        return failed("newTextureWithDescriptor");
      const std::vector<std::uint8_t> zeros(std::size_t(extent.width) * std::size_t(extent.height));
      if (auto written = write(texture, {0, 0, extent.width, extent.height}, zeros); !written)
        return std::unexpected(written.error());
      const std::uint32_t key = ++_last_id;
      _textures.emplace(key, texture);
      return texture_t{key};
    }
  }

  result_t<void> update(texture_t texture, region_t region, std::span<const std::uint8_t> data) override
  {
    const auto it = _textures.find(texture.id);
    if (it == _textures.end())
      return std::unexpected("no such texture");
    @autoreleasepool
    {
      const int width = int([it->second width]);
      const int height = int([it->second height]);
      if (region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0 || region.x + region.width > width || region.y + region.height > height ||
          data.size() != std::size_t(region.width) * std::size_t(region.height))
        return std::unexpected("a texture update that does not fit");
      return write(it->second, region, data);
    }
  }

  void destroy(texture_t texture) override
  {
    @autoreleasepool
    {
      _textures.erase(texture.id);
    }
  }

  result_t<target_t> create_target(extent_t extent) override
  {
    if (!fits(extent))
      return std::unexpected("a target of no size, or too large");
    @autoreleasepool
    {
      canvas_t canvas{.extent = extent};
      canvas.samples = make_texture(extent, target_format, MTLTextureUsageRenderTarget, target_samples);
      canvas.picture = make_texture(extent, target_format, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead, 1);
      if (!canvas.samples || !canvas.picture)
        return failed("newTextureWithDescriptor");
      const std::uint32_t key = ++_last_id;
      _canvases.emplace(key, canvas);
      return target_t{key};
    }
  }

  void destroy(target_t target) override
  {
    @autoreleasepool
    {
      _canvases.erase(target.id);
    }
  }

  [[nodiscard]] metal_view_t view(target_t target) const override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return {};
    id<MTLTexture> picture = it->second.picture;
    metal_view_t out;
    out.texture = (__bridge void *)picture;
    out.keep = std::shared_ptr<const void>(CFBridgingRetain(picture), [](const void *held) { CFRelease(held); });
    return out;
  }

  result_t<void> render(target_t target, const std::array<float, 4> &background, std::span<const scene_draw_t> scene, std::span<const draw_t> draws) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return std::unexpected("no such target");
    @autoreleasepool
    {
      auto &canvas = it->second;
      if (auto made = scene.empty() ? result_t<void>() : prepare(canvas, scene); !made)
        return made;
      id<MTLCommandBuffer> commands = begin();
      if (!commands)
        return failed("commandBuffer");
      const auto linear = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
      MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
      pass.colorAttachments[0].texture = canvas.samples;
      pass.colorAttachments[0].resolveTexture = canvas.picture;
      pass.colorAttachments[0].loadAction = MTLLoadActionClear;
      pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
      pass.colorAttachments[0].clearColor = MTLClearColorMake(linear(background[0]) * background[3], linear(background[1]) * background[3], linear(background[2]) * background[3], background[3]);
      if (!scene.empty())
      {
        pass.depthAttachment.texture = canvas.depth;
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.storeAction = MTLStoreActionDontCare;
        pass.depthAttachment.clearDepth = 1;
      }
      id<MTLRenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass];
      if (!encoder)
        return failed("renderCommandEncoderWithDescriptor");
      const auto drawn = encode(encoder, canvas.extent, scene, draws);
      [encoder endEncoding];
      canvas.drawn = true;
      // They were for this frame. The command buffer holds what they are in.
      for (const auto key : _transients)
        _buffers.erase(key);
      _transients.clear();
      if (auto sent = submit(); !sent)
        return sent;
      return drawn;
    }
  }

  result_t<std::vector<std::uint8_t>> read(target_t target) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end() || !it->second.drawn)
      return std::unexpected("a target nothing was drawn into");
    @autoreleasepool
    {
      const auto extent = it->second.extent;
      const NSUInteger row = NSUInteger(extent.width) * 4;
      const NSUInteger size = row * NSUInteger(extent.height);
      // The picture is in the GPU's own memory. A shared buffer is what the CPU can read on every Mac
      // with nothing more to ask for, where a managed one would have to be synchronized.
      id<MTLBuffer> copy = [_device newBufferWithLength:size options:MTLResourceStorageModeShared];
      id<MTLCommandBuffer> commands = copy ? begin() : nil;
      id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
      if (!blit)
        return failed("reading a target");
      [blit copyFromTexture:it->second.picture
                       sourceSlice:0
                       sourceLevel:0
                      sourceOrigin:MTLOriginMake(0, 0, 0)
                        sourceSize:MTLSizeMake(NSUInteger(extent.width), NSUInteger(extent.height), 1)
                          toBuffer:copy
                 destinationOffset:0
            destinationBytesPerRow:row
          destinationBytesPerImage:0];
      [blit endEncoding];
      if (auto sent = submit(); !sent)
        return std::unexpected(sent.error());
      [commands waitUntilCompleted];
      if ([commands status] == MTLCommandBufferStatusError)
        return failed("drawing on the GPU", [commands error]);
      const auto *bytes = static_cast<const std::uint8_t *>([copy contents]);
      return std::vector<std::uint8_t>(bytes, bytes + size);
    }
  }

  [[nodiscard]] stats_t stats() const override
  {
    return {.buffer_bytes = _buffer_bytes, .buffers = std::uint32_t(_buffers.size()), .memory_blocks = _allocations};
  }

private:
  struct attribute_t
  {
    MTLVertexFormat format;
    NSUInteger offset;
  };

  // ---- submissions

  // The command buffer being recorded: uploads as they are asked for, then the pass.
  id<MTLCommandBuffer> begin()
  {
    if (!_commands)
      _commands = [_queue commandBuffer];
    return _commands;
  }

  result_t<void> submit()
  {
    [_commands commit];
    _slots[_current].last = _commands;
    _commands = nil;
    _current = (_current + 1) % std::size(_slots);
    // The next slot's memory is written from here on, so the GPU has to be through with it.
    auto &next = _slots[_current];
    next.used = 0;
    if (!next.last)
      return {};
    id<MTLCommandBuffer> oldest = next.last;
    next.last = nil;
    [oldest waitUntilCompleted];
    if ([oldest status] == MTLCommandBufferStatusError)
      return failed("drawing on the GPU", [oldest error]);
    return {};
  }

  // `data` in memory the GPU reads for this submission only.
  result_t<slice_t> stage(std::span<const std::byte> data)
  {
    auto &slot = _slots[_current];
    NSUInteger offset = (slot.used + 15) & ~NSUInteger(15);
    if (!slot.arena || offset + data.size() > [slot.arena length])
    {
      // What is in the old one is held by those who use it.
      const NSUInteger size = std::max({NSUInteger(data.size()), arena_size, slot.arena ? [slot.arena length] * 2 : 0});
      id<MTLBuffer> larger = [_device newBufferWithLength:size options:MTLResourceStorageModeShared];
      if (!larger)
        return failed("newBufferWithLength");
      slot.arena = larger;
      offset = 0;
    }
    std::memcpy(static_cast<std::byte *>([slot.arena contents]) + offset, data.data(), data.size());
    slot.used = offset + data.size();
    return slice_t{slot.arena, offset};
  }

  // ---- textures

  static bool fits(extent_t extent)
  {
    return extent.width > 0 && extent.height > 0 && extent.width <= side_most && extent.height <= side_most;
  }

  id<MTLTexture> make_texture(extent_t extent, MTLPixelFormat format, MTLTextureUsage usage, NSUInteger samples)
  {
    MTLTextureDescriptor *info = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:NSUInteger(extent.width) height:NSUInteger(extent.height) mipmapped:NO];
    if (samples > 1)
    {
      info.textureType = MTLTextureType2DMultisample;
      info.sampleCount = samples;
    }
    info.usage = usage;
    info.storageMode = MTLStorageModePrivate;
    return [_device newTextureWithDescriptor:info];
  }

  // By a copy the GPU makes, in its turn: frames before this one still read what was there.
  result_t<void> write(id<MTLTexture> texture, region_t region, std::span<const std::uint8_t> data)
  {
    auto staged = stage(std::as_bytes(data));
    if (!staged)
      return std::unexpected(staged.error());
    id<MTLBlitCommandEncoder> blit = [begin() blitCommandEncoder];
    if (!blit)
      return failed("blitCommandEncoder");
    [blit copyFromBuffer:staged->buffer
               sourceOffset:staged->offset
          sourceBytesPerRow:NSUInteger(region.width)
        sourceBytesPerImage:0
                 sourceSize:MTLSizeMake(NSUInteger(region.width), NSUInteger(region.height), 1)
                  toTexture:texture
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:MTLOriginMake(NSUInteger(region.x), NSUInteger(region.y), 0)];
    [blit endEncoding];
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
      canvas.depth = make_texture(canvas.extent, depth_format, MTLTextureUsageRenderTarget, target_samples);
    if (!canvas.depth)
      return failed("newTextureWithDescriptor");
    if (_hiding)
      return {};
    // Now and not in open(), so that a map with no heights starts as fast as it would without.
    if (auto made = make_flat_pipelines(_over_pipelines, depth_format); !made)
      return made;
    if (auto made = make_scene_pipelines(); !made)
      return made;
    MTLDepthStencilDescriptor *info = [[MTLDepthStencilDescriptor alloc] init];
    info.depthCompareFunction = MTLCompareFunctionAlways;
    info.depthWriteEnabled = NO;
    _over = [_device newDepthStencilStateWithDescriptor:info];
    info.depthCompareFunction = MTLCompareFunctionLessEqual;
    info.depthWriteEnabled = YES;
    _hiding = _over ? [_device newDepthStencilStateWithDescriptor:info] : nil;
    if (!_hiding)
      return failed("newDepthStencilStateWithDescriptor");
    return {};
  }

  result_t<void> encode_scene(id<MTLRenderCommandEncoder> encoder, std::span<const scene_draw_t> scene)
  {
    [encoder setDepthStencilState:_hiding];
    std::optional<scene_type_t> bound;
    for (const auto &part : scene)
    {
      if (part.count == 0)
        continue;
      const auto vertices = _buffers.find(part.vertices.id);
      if (vertices == _buffers.end())
        return std::unexpected("part of a scene from a buffer that is not there");
      if (bound != part.type)
      {
        [encoder setRenderPipelineState:_scene_pipelines[std::size_t(part.type)]];
        bound = part.type;
      }
      [encoder setVertexBytes:&part.constants length:sizeof(part.constants) atIndex:constants_index];
      [encoder setFragmentBytes:&part.constants length:sizeof(part.constants) atIndex:constants_index];
      const bool point = part.type == scene_type_t::point;
      [encoder setVertexBuffer:vertices->second.buffer offset:vertices->second.offset + (point ? sizeof(solid_vertex_t) * part.first : 0) atIndex:vertices_index];
      if (point)
      {
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:part.count];
        continue;
      }
      const auto indices = _buffers.find(part.indices.id);
      if (indices == _buffers.end())
        return std::unexpected("part of a scene with no indices");
      if (part.type == scene_type_t::ground)
        [encoder setFragmentTexture:_canvases.find(part.picture.id)->second.picture atIndex:0];
      [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                          indexCount:part.count
                           indexType:MTLIndexTypeUInt32
                         indexBuffer:indices->second.buffer
                   indexBufferOffset:indices->second.offset + sizeof(std::uint32_t) * part.first];
    }
    [encoder setDepthStencilState:_over];
    return {};
  }

  // ---- drawing

  result_t<void> encode(id<MTLRenderCommandEncoder> encoder, extent_t extent, std::span<const scene_draw_t> scene, std::span<const draw_t> draws)
  {
    [encoder setViewport:MTLViewport{0, 0, double(extent.width), double(extent.height), 0, 1}];
    [encoder setVertexTexture:_blank atIndex:0];
    [encoder setVertexSamplerState:_sampler atIndex:0];
    [encoder setFragmentTexture:_blank atIndex:0];
    [encoder setFragmentSamplerState:_sampler atIndex:0];
    if (auto drawn = scene.empty() ? result_t<void>() : encode_scene(encoder, scene); !drawn)
      return drawn;
    const auto &pipelines = scene.empty() ? _pipelines : _over_pipelines;
    std::optional<draw_type_t> bound;
    for (const auto &draw : draws)
    {
      if (draw.count == 0)
        continue;
      const auto vertices = _buffers.find(draw.vertices.id);
      if (vertices == _buffers.end())
        return std::unexpected("a draw from a buffer that is not there");
      if (bound != draw.type)
      {
        [encoder setRenderPipelineState:pipelines[std::size_t(draw.type)]];
        bound = draw.type;
      }
      auto constants = draw.constants;
      constants.target[0] = float(extent.width);
      constants.target[1] = float(extent.height);
      [encoder setVertexBytes:&constants length:sizeof(constants) atIndex:constants_index];
      [encoder setFragmentBytes:&constants length:sizeof(constants) atIndex:constants_index];
      const NSUInteger stride = draw.type == draw_type_t::line ? sizeof(line_segment_t) : draw.type == draw_type_t::glyph ? sizeof(glyph_t) : 0;
      [encoder setVertexBuffer:vertices->second.buffer offset:vertices->second.offset + stride * draw.first atIndex:vertices_index];
      if (draw.type == draw_type_t::fill)
      {
        const auto indices = _buffers.find(draw.indices.id);
        if (indices == _buffers.end())
          return std::unexpected("a fill with no indices");
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                            indexCount:draw.count
                             indexType:MTLIndexTypeUInt32
                           indexBuffer:indices->second.buffer
                     indexBufferOffset:indices->second.offset + sizeof(std::uint32_t) * draw.first];
        continue;
      }
      if (draw.type == draw_type_t::glyph)
      {
        const auto texture = _textures.find(draw.texture.id);
        if (texture == _textures.end())
          return std::unexpected("glyphs with no texture");
        [encoder setFragmentTexture:texture->second atIndex:0];
      }
      [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:draw.count];
    }
    return {};
  }

  // `depth` is the format of the depth buffer of the passes they are for: a pipeline is only good for
  // passes with the same.
  result_t<void> make_flat_pipelines(std::span<id<MTLRenderPipelineState>, 3> into, MTLPixelFormat depth)
  {
    const attribute_t fill[] = {{MTLVertexFormatShort2, 0}};
    const attribute_t line[] = {{MTLVertexFormatShort4, 0}, {MTLVertexFormatFloat, offsetof(line_segment_t, along)}};
    const attribute_t glyph[] = {
      {MTLVertexFormatFloat4, 0},
      {MTLVertexFormatFloat4, offsetof(glyph_t, box)},
      {MTLVertexFormatUShort4, offsetof(glyph_t, texels)},
      {MTLVertexFormatUChar4Normalized, offsetof(glyph_t, color)},
      {MTLVertexFormatFloat, offsetof(glyph_t, grow)},
    };
    if (auto made = make_pipeline(into[0], depth, @"fill_vertex", @"fill_fragment", MTLVertexStepFunctionPerVertex, sizeof(fill_vertex_t), fill); !made)
      return made;
    if (auto made = make_pipeline(into[1], depth, @"line_vertex", @"line_fragment", MTLVertexStepFunctionPerInstance, sizeof(line_segment_t), line); !made)
      return made;
    return make_pipeline(into[2], depth, @"glyph_vertex", @"glyph_fragment", MTLVertexStepFunctionPerInstance, sizeof(glyph_t), glyph);
  }

  result_t<void> make_scene_pipelines()
  {
    const attribute_t solid[] = {
      {MTLVertexFormatShort2, 0},
      {MTLVertexFormatFloat, offsetof(solid_vertex_t, z)},
      {MTLVertexFormatUChar4Normalized, offsetof(solid_vertex_t, look)},
    };
    constexpr NSUInteger stride = sizeof(solid_vertex_t);
    if (auto made = make_pipeline(_scene_pipelines[0], depth_format, @"ground_vertex", @"ground_fragment", MTLVertexStepFunctionPerVertex, stride, solid); !made)
      return made;
    if (auto made = make_pipeline(_scene_pipelines[1], depth_format, @"solid_vertex", @"solid_fragment", MTLVertexStepFunctionPerVertex, stride, solid); !made)
      return made;
    return make_pipeline(_scene_pipelines[2], depth_format, @"point_vertex", @"point_fragment", MTLVertexStepFunctionPerInstance, stride, solid);
  }

  result_t<void> make_pipeline(id<MTLRenderPipelineState> __strong &into, MTLPixelFormat depth, NSString *vertex, NSString *fragment, MTLVertexStepFunction step, NSUInteger stride,
                               std::span<const attribute_t> attributes)
  {
    MTLVertexDescriptor *vertices = [MTLVertexDescriptor vertexDescriptor];
    for (NSUInteger i = 0; i < attributes.size(); ++i)
    {
      vertices.attributes[i].format = attributes[i].format;
      vertices.attributes[i].offset = attributes[i].offset;
      vertices.attributes[i].bufferIndex = vertices_index;
    }
    vertices.layouts[vertices_index].stride = stride;
    vertices.layouts[vertices_index].stepFunction = step;
    vertices.layouts[vertices_index].stepRate = 1;

    MTLRenderPipelineDescriptor *info = [[MTLRenderPipelineDescriptor alloc] init];
    info.vertexFunction = [_library newFunctionWithName:vertex];
    info.fragmentFunction = [_library newFunctionWithName:fragment];
    if (!info.vertexFunction || !info.fragmentFunction)
      return std::unexpected("the Metal shaders are not all there");
    info.vertexDescriptor = vertices;
    info.rasterSampleCount = target_samples;
    info.depthAttachmentPixelFormat = depth;
    // Colour is premultiplied and linear; the sRGB format encodes it.
    MTLRenderPipelineColorAttachmentDescriptor *color = info.colorAttachments[0];
    color.pixelFormat = target_format;
    color.blendingEnabled = YES;
    color.rgbBlendOperation = MTLBlendOperationAdd;
    color.alphaBlendOperation = MTLBlendOperationAdd;
    color.sourceRGBBlendFactor = MTLBlendFactorOne;
    color.sourceAlphaBlendFactor = MTLBlendFactorOne;
    color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    NSError *error = nil;
    into = [_device newRenderPipelineStateWithDescriptor:info error:&error];
    if (!into)
      return failed("making a Metal pipeline", error);
    return {};
  }

  id<MTLDevice> _device = nil;
  id<MTLCommandQueue> _queue = nil;
  id<MTLLibrary> _library = nil;
  // By draw_type_t, on the map alone and over a scene; and by scene_type_t.
  std::array<id<MTLRenderPipelineState>, 3> _pipelines = {};
  std::array<id<MTLRenderPipelineState>, 3> _over_pipelines = {};
  std::array<id<MTLRenderPipelineState>, 3> _scene_pipelines = {};
  // For the parts of a scene, and for what is drawn over them.
  id<MTLDepthStencilState> _hiding = nil;
  id<MTLDepthStencilState> _over = nil;
  id<MTLSamplerState> _sampler = nil;
  id<MTLTexture> _blank = nil;

  // A frame of a map with heights is some submissions, and the CPU should not have to wait for its own.
  slot_t _slots[8];
  std::size_t _current = 0;
  id<MTLCommandBuffer> _commands = nil;

  std::uint32_t _last_id = 0;
  std::unordered_map<std::uint32_t, stored_t> _buffers;
  std::unordered_map<std::uint32_t, id<MTLTexture>> _textures;
  std::unordered_map<std::uint32_t, canvas_t> _canvases;
  std::vector<std::uint32_t> _transients;
  std::uint64_t _buffer_bytes = 0;
  std::uint32_t _allocations = 0;
};
} // namespace

result_t<std::unique_ptr<metal_device_t>> create_metal_device(void *shared)
{
  @autoreleasepool
  {
    id<MTLDevice> device = shared ? (__bridge id<MTLDevice>)shared : MTLCreateSystemDefaultDevice();
    if (!device)
      return std::unexpected("no Metal device");
    auto made = std::make_unique<metal_impl_t>(device);
    if (auto opened = made->open(); !opened)
      return std::unexpected(opened.error());
    return made;
  }
}
} // namespace tessera::gpu
