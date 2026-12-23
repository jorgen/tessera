#include "tessera/gpu/d3d11.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

#include "d3d_common.h"

#include <d3d11.h>

#include "shaders/map_dxbc.h"

namespace tessera::gpu
{
namespace
{
using namespace d3d;

// Of render(), and a frame of a map with heights is some of those: the CPU should not have to wait for
// its own.
constexpr UINT frames_in_flight = 8;
constexpr UINT transient_size = 256u << 10;

// The picture is what others sample, and may outlive the target. The runtime keeps what the GPU
// still reads or writes for as long as it does, here and for every other object.
struct canvas_t
{
  ComPtr<ID3D11Texture2D> samples;
  ComPtr<ID3D11RenderTargetView> samples_view;
  ComPtr<ID3D11Texture2D> picture;
  ComPtr<ID3D11ShaderResourceView> picture_view;
  ComPtr<ID3D11DepthStencilView> depth_view; // once it has shown a scene
  extent_t extent;
  bool drawn = false;
};

struct stored_t
{
  ComPtr<ID3D11Buffer> buffer;
  UINT offset = 0; // a transient shares its buffer
  std::uint64_t size = 0;
  bool transient = false;
};

struct glyph_texture_t
{
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11ShaderResourceView> view;
  extent_t extent;
};

struct pipeline_t
{
  ComPtr<ID3D11InputLayout> layout;
  ComPtr<ID3D11VertexShader> vertex;
  ComPtr<ID3D11PixelShader> pixel;
  UINT stride = 0;
};

bool fits(extent_t extent)
{
  constexpr int most = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  return extent.width > 0 && extent.height > 0 && extent.width <= most && extent.height <= most;
}

class d3d11_impl_t final : public d3d11_device_t
{
public:
  explicit d3d11_impl_t(ComPtr<ID3D11Device> device)
    : _device(std::move(device))
  {
    _device->GetImmediateContext(&_context);
  }

  ~d3d11_impl_t() override
  {
    print();
  }

  result_t<void> open(bool debug)
  {
    if (debug)
      _device.As(&_messages);
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC description{};
    if (SUCCEEDED(_device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&description)))
      _name = "d3d11: " + narrow(description.Description);

    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(constants_t);
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (const auto result = _device->CreateBuffer(&constants, nullptr, &_constants); FAILED(result))
      return failed("CreateBuffer", result);
    D3D11_QUERY_DESC query{};
    query.Query = D3D11_QUERY_EVENT;
    for (auto &done : _done)
    {
      if (const auto result = _device->CreateQuery(&query, &done); FAILED(result))
        return failed("CreateQuery", result);
    }
    // Colour is premultiplied and linear; the sRGB format encodes it.
    D3D11_BLEND_DESC blend{};
    auto &over = blend.RenderTarget[0];
    over.BlendEnable = TRUE;
    over.SrcBlend = over.SrcBlendAlpha = D3D11_BLEND_ONE;
    over.DestBlend = over.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    over.BlendOp = over.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    over.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (const auto result = _device->CreateBlendState(&blend, &_blend); FAILED(result))
      return failed("CreateBlendState", result);
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    if (const auto result = _device->CreateRasterizerState(&raster, &_raster); FAILED(result))
      return failed("CreateRasterizerState", result);
    D3D11_DEPTH_STENCIL_DESC hiding{};
    hiding.DepthEnable = TRUE;
    hiding.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    hiding.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (const auto result = _device->CreateDepthStencilState(&hiding, &_hiding); FAILED(result))
      return failed("CreateDepthStencilState", result);
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxAnisotropy = 1;
    if (const auto result = _device->CreateSamplerState(&sampler, &_sampler); FAILED(result))
      return failed("CreateSamplerState", result);
    return make_pipelines();
  }

  [[nodiscard]] std::string name() const override
  {
    return _name;
  }

  [[nodiscard]] void *handle() const override
  {
    return _device.Get();
  }

  // Each is a buffer of the API's: the driver already packs small ones into shared memory.
  result_t<buffer_t> create_buffer(buffer_kind_t kind, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    if (data.size() > UINT32_MAX)
      return std::unexpected("a buffer that is too large");
    D3D11_BUFFER_DESC info{};
    info.ByteWidth = UINT(data.size());
    info.Usage = D3D11_USAGE_IMMUTABLE;
    info.BindFlags = kind == buffer_kind_t::index ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER;
    const D3D11_SUBRESOURCE_DATA content{data.data(), 0, 0};
    stored_t stored{.size = data.size()};
    if (const auto result = _device->CreateBuffer(&info, &content, &stored.buffer); FAILED(result))
      return failed("CreateBuffer", result);
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, std::move(stored));
    _buffer_bytes += data.size();
    return buffer_t{id};
  }

  // All of a frame's go one after another into one buffer. The first of a frame discards what the
  // last frame wrote, so the driver gives it other memory if the GPU still reads that.
  result_t<buffer_t> create_transient(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    if (data.size() > UINT32_MAX / 4)
      return std::unexpected("a buffer that is too large");
    UINT offset = _transients.empty() ? 0 : (_shared_used + 15) & ~15u;
    if (!_shared || data.size() > _shared_size - std::min(offset, _shared_size))
    {
      // What this frame already put in the old one keeps it.
      const UINT size = std::bit_ceil(std::max(UINT(data.size()), _shared ? _shared_size + 1 : transient_size));
      D3D11_BUFFER_DESC info{};
      info.ByteWidth = size;
      info.Usage = D3D11_USAGE_DYNAMIC;
      info.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER;
      info.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      ComPtr<ID3D11Buffer> larger;
      if (const auto result = _device->CreateBuffer(&info, nullptr, &larger); FAILED(result))
        return failed("CreateBuffer", result);
      _shared = std::move(larger);
      _shared_size = size;
      offset = 0;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (const auto result = _context->Map(_shared.Get(), 0, offset == 0 ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped); FAILED(result))
      return failed("Map", result);
    std::memcpy(static_cast<std::byte *>(mapped.pData) + offset, data.data(), data.size());
    _context->Unmap(_shared.Get(), 0);
    _shared_used = offset + UINT(data.size());
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, stored_t{.buffer = _shared, .offset = offset, .size = data.size(), .transient = true});
    _transients.push_back(id);
    return buffer_t{id};
  }

  void destroy(buffer_t buffer) override
  {
    const auto it = _buffers.find(buffer.id);
    if (it == _buffers.end() || it->second.transient)
      return;
    _buffer_bytes -= it->second.size;
    _buffers.erase(it);
  }

  result_t<texture_t> create_texture(extent_t extent) override
  {
    if (!fits(extent))
      return std::unexpected("a texture of a size there cannot be");
    glyph_texture_t made{.extent = extent};
    D3D11_TEXTURE2D_DESC info{};
    info.Width = UINT(extent.width);
    info.Height = UINT(extent.height);
    info.MipLevels = 1;
    info.ArraySize = 1;
    info.Format = DXGI_FORMAT_R8_UNORM;
    info.SampleDesc.Count = 1;
    info.Usage = D3D11_USAGE_DEFAULT;
    info.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const std::vector<std::uint8_t> zero(std::size_t(extent.width) * std::size_t(extent.height));
    const D3D11_SUBRESOURCE_DATA content{zero.data(), info.Width, 0};
    if (const auto result = _device->CreateTexture2D(&info, &content, &made.texture); FAILED(result))
      return failed("CreateTexture2D", result);
    if (const auto result = _device->CreateShaderResourceView(made.texture.Get(), nullptr, &made.view); FAILED(result))
      return failed("CreateShaderResourceView", result);
    const std::uint32_t id = ++_last_id;
    _textures.emplace(id, std::move(made));
    return texture_t{id};
  }

  result_t<void> update(texture_t texture, region_t region, std::span<const std::uint8_t> data) override
  {
    const auto it = _textures.find(texture.id);
    if (it == _textures.end())
      return std::unexpected("no such texture");
    const auto extent = it->second.extent;
    if (region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0 || region.width > extent.width - region.x || region.height > extent.height - region.y ||
        data.size() != std::size_t(region.width) * std::size_t(region.height))
      return std::unexpected("a texture update that does not fit");
    const D3D11_BOX box{UINT(region.x), UINT(region.y), 0, UINT(region.x + region.width), UINT(region.y + region.height), 1};
    _context->UpdateSubresource(it->second.texture.Get(), 0, &box, data.data(), UINT(region.width), 0);
    return {};
  }

  void destroy(texture_t texture) override
  {
    _textures.erase(texture.id);
  }

  result_t<target_t> create_target(extent_t extent) override
  {
    if (!fits(extent))
      return std::unexpected("a target of a size there cannot be");
    auto canvas = std::make_shared<canvas_t>();
    canvas->extent = extent;
    D3D11_TEXTURE2D_DESC info{};
    info.Width = UINT(extent.width);
    info.Height = UINT(extent.height);
    info.MipLevels = 1;
    info.ArraySize = 1;
    info.Format = target_format;
    info.SampleDesc.Count = target_samples;
    info.Usage = D3D11_USAGE_DEFAULT;
    info.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (const auto result = _device->CreateTexture2D(&info, nullptr, &canvas->samples); FAILED(result))
      return failed("CreateTexture2D", result);
    if (const auto result = _device->CreateRenderTargetView(canvas->samples.Get(), nullptr, &canvas->samples_view); FAILED(result))
      return failed("CreateRenderTargetView", result);
    info.SampleDesc.Count = 1;
    info.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (const auto result = _device->CreateTexture2D(&info, nullptr, &canvas->picture); FAILED(result))
      return failed("CreateTexture2D", result);
    if (const auto result = _device->CreateShaderResourceView(canvas->picture.Get(), nullptr, &canvas->picture_view); FAILED(result))
      return failed("CreateShaderResourceView", result);
    const std::uint32_t id = ++_last_id;
    _canvases.emplace(id, std::move(canvas));
    return target_t{id};
  }

  void destroy(target_t target) override
  {
    _canvases.erase(target.id);
  }

  [[nodiscard]] d3d11_view_t view(target_t target) const override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return {};
    // A reference to the view alone, which holds the picture and not the samples.
    const auto shown = std::make_shared<const ComPtr<ID3D11ShaderResourceView>>(it->second->picture_view);
    return {.shader_resource_view = shown->Get(), .keep = shown};
  }

  result_t<void> render(target_t target, const std::array<float, 4> &background, std::span<const scene_draw_t> scene, std::span<const draw_t> draws) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return std::unexpected("no such target");
    auto &canvas = *it->second;
    auto &context = *_context.Get();
    if (!scene.empty())
    {
      if (auto made = prepare(canvas, scene); !made)
        return made;
    }

    // Whoever else draws with this context leaves anything in it, shader stages not used here too. And
    // the ground of the last scene may have shown the picture this one is resolved into.
    context.ClearState();
    context.OMSetRenderTargets(1, canvas.samples_view.GetAddressOf(), scene.empty() ? nullptr : canvas.depth_view.Get());
    context.OMSetBlendState(_blend.Get(), nullptr, 0xffffffff);
    context.ClearRenderTargetView(canvas.samples_view.Get(), clear_color(background).data());
    const D3D11_VIEWPORT viewport{0, 0, float(canvas.extent.width), float(canvas.extent.height), 0, 1};
    context.RSSetViewports(1, &viewport);
    context.RSSetState(_raster.Get());
    context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context.VSSetConstantBuffers(0, 1, _constants.GetAddressOf());
    context.PSSetConstantBuffers(0, 1, _constants.GetAddressOf());
    context.PSSetSamplers(0, 1, _sampler.GetAddressOf());

    result_t<void> drawn;
    if (!scene.empty())
    {
      context.ClearDepthStencilView(canvas.depth_view.Get(), D3D11_CLEAR_DEPTH, 1, 0);
      context.OMSetDepthStencilState(_hiding.Get(), 0);
      drawn = record_scene(scene);
      // What is drawn over it has no depth.
      context.OMSetRenderTargets(1, canvas.samples_view.GetAddressOf(), nullptr);
    }
    if (drawn)
      drawn = record(canvas, draws);

    context.OMSetRenderTargets(0, nullptr, nullptr);
    context.ResolveSubresource(canvas.picture.Get(), 0, canvas.samples.Get(), 0, target_format);
    canvas.drawn = true;
    // They were for this frame.
    for (const auto id : _transients)
      _buffers.erase(id);
    _transients.clear();
    context.End(_done[_current].Get());
    _asked[_current] = true;
    _current = (_current + 1) % frames_in_flight;
    auto waited = wait_for_oldest();
    print();
    return drawn ? waited : drawn;
  }

  result_t<std::vector<std::uint8_t>> read(target_t target) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end() || !it->second->drawn)
      return std::unexpected("a target nothing was drawn into");
    const auto &canvas = *it->second;
    D3D11_TEXTURE2D_DESC info{};
    canvas.picture->GetDesc(&info);
    info.Usage = D3D11_USAGE_STAGING;
    info.BindFlags = 0;
    info.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> copy;
    if (const auto result = _device->CreateTexture2D(&info, nullptr, &copy); FAILED(result))
      return failed("CreateTexture2D", result);
    _context->CopyResource(copy.Get(), canvas.picture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (const auto result = _context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped); FAILED(result))
      return failed("Map", result);
    const std::size_t row = std::size_t(canvas.extent.width) * 4;
    std::vector<std::uint8_t> out(row * std::size_t(canvas.extent.height));
    for (std::size_t y = 0; y < std::size_t(canvas.extent.height); ++y)
      std::memcpy(out.data() + y * row, static_cast<const std::byte *>(mapped.pData) + y * mapped.RowPitch, row);
    _context->Unmap(copy.Get(), 0);
    print();
    return out;
  }

  [[nodiscard]] stats_t stats() const override
  {
    return {.buffer_bytes = _buffer_bytes, .buffers = std::uint32_t(_buffers.size()), .memory_blocks = std::uint32_t(_buffers.size() - _transients.size())};
  }

private:
  // What a target needs to show a scene.
  result_t<void> prepare(canvas_t &canvas, std::span<const scene_draw_t> scene)
  {
    for (const auto &part : scene)
    {
      if (part.type != scene_type_t::ground)
        continue;
      const auto it = _canvases.find(part.picture.id);
      if (it == _canvases.end() || !it->second->drawn || it->second.get() == &canvas)
        return std::unexpected("ground with no picture");
    }
    if (canvas.depth_view)
      return {};
    D3D11_TEXTURE2D_DESC info{};
    canvas.samples->GetDesc(&info);
    info.Format = depth_format;
    info.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ComPtr<ID3D11Texture2D> depth;
    if (const auto result = _device->CreateTexture2D(&info, nullptr, &depth); FAILED(result))
      return failed("CreateTexture2D", result);
    if (const auto result = _device->CreateDepthStencilView(depth.Get(), nullptr, &canvas.depth_view); FAILED(result))
      return failed("CreateDepthStencilView", result);
    return {};
  }

  result_t<void> record_scene(std::span<const scene_draw_t> scene)
  {
    auto &context = *_context.Get();
    std::optional<scene_type_t> bound;
    for (const auto &part : scene)
    {
      if (part.count == 0)
        continue;
      const auto &pipeline = _scene_pipelines[std::size_t(part.type)];
      if (bound != part.type)
      {
        bind(pipeline);
        bound = part.type;
      }
      const auto vertices = _buffers.find(part.vertices.id);
      if (vertices == _buffers.end())
        return std::unexpected("part of a scene from a buffer that is not there");
      context.IASetVertexBuffers(0, 1, vertices->second.buffer.GetAddressOf(), &pipeline.stride, &vertices->second.offset);
      if (auto set = set_constants(&part.constants); !set)
        return set;
      if (part.type == scene_type_t::point)
      {
        context.DrawInstanced(6, part.count, 0, part.first);
        continue;
      }
      const auto indices = _buffers.find(part.indices.id);
      if (indices == _buffers.end())
        return std::unexpected("part of a scene with no indices");
      context.IASetIndexBuffer(indices->second.buffer.Get(), DXGI_FORMAT_R32_UINT, indices->second.offset);
      if (part.type == scene_type_t::ground)
        context.PSSetShaderResources(0, 1, _canvases.find(part.picture.id)->second->picture_view.GetAddressOf());
      context.DrawIndexed(part.count, part.first, 0);
    }
    return {};
  }

  void bind(const pipeline_t &pipeline)
  {
    _context->IASetInputLayout(pipeline.layout.Get());
    _context->VSSetShader(pipeline.vertex.Get(), nullptr, 0);
    _context->PSSetShader(pipeline.pixel.Get(), nullptr, 0);
  }

  // Of a draw or of part of a scene: the block is the same size.
  result_t<void> set_constants(const void *constants)
  {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (const auto result = _context->Map(_constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped); FAILED(result))
      return failed("Map", result);
    std::memcpy(mapped.pData, constants, sizeof(constants_t));
    _context->Unmap(_constants.Get(), 0);
    return {};
  }

  result_t<void> record(const canvas_t &canvas, std::span<const draw_t> draws)
  {
    auto &context = *_context.Get();
    std::optional<draw_type_t> bound;
    buffer_t vertices;
    buffer_t indices;
    texture_t texture;
    for (const auto &draw : draws)
    {
      if (draw.count == 0)
        continue;
      const auto &pipeline = _pipelines[std::size_t(draw.type)];
      // The type says how far apart the vertices are, so it goes with the buffer.
      const bool other_type = bound != draw.type;
      if (other_type)
      {
        bind(pipeline);
        bound = draw.type;
      }
      if (other_type || vertices != draw.vertices)
      {
        const auto found = _buffers.find(draw.vertices.id);
        if (found == _buffers.end())
          return std::unexpected("a draw from a buffer that is not there");
        context.IASetVertexBuffers(0, 1, found->second.buffer.GetAddressOf(), &pipeline.stride, &found->second.offset);
        vertices = draw.vertices;
      }
      if (draw.type == draw_type_t::fill && indices != draw.indices)
      {
        const auto found = _buffers.find(draw.indices.id);
        if (found == _buffers.end())
          return std::unexpected("a fill with no indices");
        context.IASetIndexBuffer(found->second.buffer.Get(), DXGI_FORMAT_R32_UINT, found->second.offset);
        indices = draw.indices;
      }
      if (draw.type == draw_type_t::glyph && (!texture || texture.id != draw.texture.id))
      {
        const auto found = _textures.find(draw.texture.id);
        if (found == _textures.end())
          return std::unexpected("glyphs with no texture");
        context.PSSetShaderResources(0, 1, found->second.view.GetAddressOf());
        texture = draw.texture;
      }
      auto constants = draw.constants;
      constants.target[0] = float(canvas.extent.width);
      constants.target[1] = float(canvas.extent.height);
      if (auto set = set_constants(&constants); !set)
        return set;
      if (draw.type == draw_type_t::fill)
        context.DrawIndexed(draw.count, draw.first, 0);
      else
        context.DrawInstanced(6, draw.count, 0, draw.first);
    }
    return {};
  }

  // Nothing else holds back a program that never presents. Asking also sends the GPU what the driver
  // still holds back, so render() needs no Flush: one a frame costs more than it saves, and a program
  // that shows the picture has one in its Present. And it says when the device is gone.
  result_t<void> wait_for_oldest()
  {
    if (!std::exchange(_asked[_current], false))
      return {};
    for (;;)
    {
      const auto result = _context->GetData(_done[_current].Get(), nullptr, 0, 0);
      if (result == S_OK)
        return {};
      if (FAILED(result))
        return failed("the Direct3D 11 device", _device->GetDeviceRemovedReason());
      std::this_thread::yield();
    }
  }

  void print() const
  {
    print_messages<D3D11_MESSAGE>(_messages.Get(), "d3d11", D3D11_MESSAGE_SEVERITY_WARNING);
  }

  result_t<void> make_pipelines()
  {
    constexpr auto vertex = D3D11_INPUT_PER_VERTEX_DATA;
    constexpr auto instance = D3D11_INPUT_PER_INSTANCE_DATA;
    const D3D11_INPUT_ELEMENT_DESC fill[] = {{"POSITION", 0, DXGI_FORMAT_R16G16_SINT, 0, 0, vertex, 0}};
    const D3D11_INPUT_ELEMENT_DESC line[] = {
      {"ENDS", 0, DXGI_FORMAT_R16G16B16A16_SINT, 0, 0, instance, 1},
      {"ALONG", 0, DXGI_FORMAT_R32_FLOAT, 0, offsetof(line_segment_t, along), instance, 1},
    };
    const D3D11_INPUT_ELEMENT_DESC glyph[] = {
      {"PEN", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, instance, 1},
      {"BOX", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(glyph_t, box), instance, 1},
      {"TEXELS", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, offsetof(glyph_t, texels), instance, 1},
      {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(glyph_t, color), instance, 1},
      {"GROW", 0, DXGI_FORMAT_R32_FLOAT, 0, offsetof(glyph_t, grow), instance, 1},
    };
    const D3D11_INPUT_ELEMENT_DESC solid[] = {
      {"POSITION", 0, DXGI_FORMAT_R16G16_SINT, 0, 0, vertex, 0},
      {"HEIGHT", 0, DXGI_FORMAT_R32_FLOAT, 0, offsetof(solid_vertex_t, z), vertex, 0},
      {"LOOK", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(solid_vertex_t, look), vertex, 0},
    };
    auto point = std::to_array(solid);
    for (auto &attribute : point)
    {
      attribute.InputSlotClass = instance;
      attribute.InstanceDataStepRate = 1;
    }
    if (auto made = make_pipeline(_pipelines[0], shaders::fill_vertex_dxbc, shaders::fill_fragment_dxbc, sizeof(fill_vertex_t), fill); !made)
      return made;
    if (auto made = make_pipeline(_pipelines[1], shaders::line_vertex_dxbc, shaders::line_fragment_dxbc, sizeof(line_segment_t), line); !made)
      return made;
    if (auto made = make_pipeline(_pipelines[2], shaders::glyph_vertex_dxbc, shaders::glyph_fragment_dxbc, sizeof(glyph_t), glyph); !made)
      return made;
    if (auto made = make_pipeline(_scene_pipelines[0], shaders::ground_vertex_dxbc, shaders::ground_fragment_dxbc, sizeof(solid_vertex_t), solid); !made)
      return made;
    if (auto made = make_pipeline(_scene_pipelines[1], shaders::solid_vertex_dxbc, shaders::solid_fragment_dxbc, sizeof(solid_vertex_t), solid); !made)
      return made;
    return make_pipeline(_scene_pipelines[2], shaders::point_vertex_dxbc, shaders::point_fragment_dxbc, sizeof(solid_vertex_t), point);
  }

  result_t<void> make_pipeline(pipeline_t &made, std::span<const std::uint32_t> vertex, std::span<const std::uint32_t> fragment, UINT stride, std::span<const D3D11_INPUT_ELEMENT_DESC> attributes)
  {
    made.stride = stride;
    if (const auto result = _device->CreateVertexShader(vertex.data(), vertex.size_bytes(), nullptr, &made.vertex); FAILED(result))
      return failed("CreateVertexShader", result);
    if (const auto result = _device->CreatePixelShader(fragment.data(), fragment.size_bytes(), nullptr, &made.pixel); FAILED(result))
      return failed("CreatePixelShader", result);
    if (const auto result = _device->CreateInputLayout(attributes.data(), UINT(attributes.size()), vertex.data(), vertex.size_bytes(), &made.layout); FAILED(result))
      return failed("CreateInputLayout", result);
    return {};
  }

  ComPtr<ID3D11Device> _device;
  ComPtr<ID3D11DeviceContext> _context;
  ComPtr<ID3D11InfoQueue> _messages;
  std::string _name = "d3d11";

  // Whether the GPU is through with each of the last frames.
  ComPtr<ID3D11Query> _done[frames_in_flight];
  bool _asked[frames_in_flight]{};
  UINT _current = 0;

  std::uint32_t _last_id = 0;
  std::unordered_map<std::uint32_t, stored_t> _buffers;
  std::unordered_map<std::uint32_t, glyph_texture_t> _textures;
  std::unordered_map<std::uint32_t, std::shared_ptr<canvas_t>> _canvases;
  std::uint64_t _buffer_bytes = 0;

  // The transients of the frame being made, and what they are in.
  std::vector<std::uint32_t> _transients;
  ComPtr<ID3D11Buffer> _shared;
  UINT _shared_size = 0;
  UINT _shared_used = 0;

  ComPtr<ID3D11Buffer> _constants;
  ComPtr<ID3D11BlendState> _blend;
  ComPtr<ID3D11RasterizerState> _raster;
  ComPtr<ID3D11DepthStencilState> _hiding;
  ComPtr<ID3D11SamplerState> _sampler;
  // By draw_type_t, and by scene_type_t.
  pipeline_t _pipelines[3];
  pipeline_t _scene_pipelines[3];
};

result_t<std::unique_ptr<d3d11_device_t>> open_on(ComPtr<ID3D11Device> device, bool debug)
{
  auto made = std::make_unique<d3d11_impl_t>(std::move(device));
  if (auto opened = made->open(debug); !opened)
    return std::unexpected(opened.error());
  return made;
}
} // namespace

result_t<std::unique_ptr<d3d11_device_t>> create_d3d11_device()
{
  // Never closed: the driver may still have something to do when the last device is gone.
  static const auto create = load<PFN_D3D11_CREATE_DEVICE>(LoadLibraryW(L"d3d11.dll"), "D3D11CreateDevice");
  if (!create)
    return std::unexpected("no d3d11.dll on this system");
  bool debug = asked_for("TESSERA_D3D_DEBUG");
  HRESULT result = E_FAIL;
  for (const auto type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
  {
    if (type == D3D_DRIVER_TYPE_HARDWARE && asked_for("TESSERA_D3D11_WARP"))
      continue;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    ComPtr<ID3D11Device> device;
    const auto attempt = [&] { return create(nullptr, type, nullptr, debug ? D3D11_CREATE_DEVICE_DEBUG : 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, nullptr); };
    result = attempt();
    if (debug && result == DXGI_ERROR_SDK_COMPONENT_MISSING)
    {
      std::fprintf(stderr, "tessera: the Direct3D 11 debug layer is not installed, so nothing is validated\n");
      debug = false;
      result = attempt();
    }
    if (SUCCEEDED(result))
      return open_on(std::move(device), debug);
  }
  return failed("D3D11CreateDevice", result);
}

result_t<std::unique_ptr<d3d11_device_t>> create_d3d11_device(void *shared)
{
  if (!shared)
    return std::unexpected("no device was given");
  ComPtr<ID3D11Device> device(static_cast<ID3D11Device *>(shared));
  if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
    return std::unexpected("the device is below feature level 11_0");
  return open_on(std::move(device), false);
}
} // namespace tessera::gpu
