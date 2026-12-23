#include "tessera/gpu/d3d12.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <utility>

#include "d3d_common.h"

#include <d3d12.h>

#include "range_allocator.h"
#include "shaders/map_dxbc.h"

namespace tessera::gpu
{
namespace
{
using namespace d3d;

constexpr UINT textures_most = 16;
constexpr std::uint64_t block_size = 16u << 20;
constexpr std::uint64_t arena_size = 4u << 20;
constexpr auto shown = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

struct library_t
{
  PFN_D3D12_CREATE_DEVICE create_device = nullptr;
  PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize = nullptr;
  PFN_D3D12_GET_DEBUG_INTERFACE get_debug = nullptr;
  HRESULT(WINAPI *create_factory)(UINT, REFIID, void **) = nullptr;
};

// Never closed: the driver may still have something to do when the last device is gone.
const library_t &library()
{
  static const library_t opened = []
  {
    const HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
    const HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    return library_t{.create_device = load<PFN_D3D12_CREATE_DEVICE>(d3d12, "D3D12CreateDevice"),
                     .serialize = load<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(d3d12, "D3D12SerializeRootSignature"),
                     .get_debug = load<PFN_D3D12_GET_DEBUG_INTERFACE>(d3d12, "D3D12GetDebugInterface"),
                     .create_factory = load<decltype(library_t::create_factory)>(dxgi, "CreateDXGIFactory2")};
  }();
  return opened;
}

D3D12_RESOURCE_BARRIER turned(ID3D12Resource *resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
  return barrier;
}

result_t<ComPtr<ID3D12Resource>> make_buffer(ID3D12Device &device, D3D12_HEAP_TYPE heap, std::uint64_t size)
{
  D3D12_HEAP_PROPERTIES where{};
  where.Type = heap;
  D3D12_RESOURCE_DESC info{};
  info.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  info.Width = size;
  info.Height = 1;
  info.DepthOrArraySize = 1;
  info.MipLevels = 1;
  info.SampleDesc.Count = 1;
  info.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  const auto state = heap == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : heap == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON;
  ComPtr<ID3D12Resource> made;
  if (const auto result = device.CreateCommittedResource(&where, D3D12_HEAP_FLAG_NONE, &info, state, nullptr, IID_PPV_ARGS(&made)); FAILED(result))
    return failed("CreateCommittedResource", result);
  return made;
}

// Its texels are zero: memory comes cleared unless D3D12_HEAP_FLAG_CREATE_NOT_ZEROED says otherwise.
result_t<ComPtr<ID3D12Resource>> make_image(ID3D12Device &device, extent_t extent, DXGI_FORMAT format, UINT samples, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
  constexpr int most = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  if (extent.width <= 0 || extent.height <= 0 || extent.width > most || extent.height > most)
    return std::unexpected("an image of a size there cannot be");
  D3D12_HEAP_PROPERTIES where{};
  where.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC info{};
  info.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  info.Width = UINT64(extent.width);
  info.Height = UINT(extent.height);
  info.DepthOrArraySize = 1;
  info.MipLevels = 1;
  info.Format = format;
  info.SampleDesc.Count = samples;
  info.Flags = flags;
  ComPtr<ID3D12Resource> made;
  if (const auto result = device.CreateCommittedResource(&where, D3D12_HEAP_FLAG_NONE, &info, state, nullptr, IID_PPV_ARGS(&made)); FAILED(result))
    return failed("CreateCommittedResource", result);
  return made;
}

// What a target draws into, and the picture others sample, which may outlive it. Between frames the
// samples are ready to be drawn into and the picture to be sampled.
struct canvas_t
{
  ComPtr<ID3D12Resource> samples;
  ComPtr<ID3D12Resource> picture;
  extent_t extent;
  bool drawn = false;
};

// One large buffer that many share. Not a heap with a resource for each: those start 64 KB apart,
// and most of a tile's are smaller.
struct block_t
{
  ComPtr<ID3D12Resource> buffer;
  range_allocator_t ranges;
  bool written = false; // in what is being recorded
};

struct stored_t
{
  D3D12_GPU_VIRTUAL_ADDRESS address = 0;
  std::uint64_t size = 0;
  block_t *block = nullptr; // null for a transient
  std::uint64_t at = 0;     // in the block
};

struct glyph_texture_t
{
  ComPtr<ID3D12Resource> texture;
  UINT descriptor = 0;
  extent_t extent;
};

// Memory the CPU writes: what is on its way to the GPU, and what one frame reads directly.
struct arena_t
{
  ComPtr<ID3D12Resource> buffer;
  std::byte *mapped = nullptr;
  std::uint64_t size = 0;
  std::uint64_t used = 0;
};

struct slice_t
{
  ID3D12Resource *buffer = nullptr;
  std::uint64_t offset = 0;
  std::byte *mapped = nullptr;
};

// One submission. Uploads are recorded as they are asked for, the drawing by render(). What is
// destroyed meanwhile waits here until the fence says the GPU has passed it.
struct slot_t
{
  ComPtr<ID3D12CommandAllocator> allocator;
  UINT64 fence = 0; // what the queue signals after it; 0 when it was not submitted
  std::vector<arena_t> arenas;
  std::vector<stored_t> dead_buffers;
  std::vector<glyph_texture_t> dead_textures;
  std::vector<std::shared_ptr<canvas_t>> held;
  std::vector<std::uint32_t> transients;
};

class d3d12_impl_t final : public d3d12_device_t
{
public:
  d3d12_impl_t(ComPtr<ID3D12Device> device, ComPtr<ID3D12CommandQueue> queue)
    : _device(std::move(device))
    , _queue(std::move(queue))
  {
  }

  ~d3d12_impl_t() override
  {
    if (_fence && SUCCEEDED(_queue->Signal(_fence.Get(), ++_last_fence)))
      _fence->SetEventOnCompletion(_last_fence, nullptr);
    print();
  }

  result_t<void> open(std::string name, bool debug)
  {
    _name = std::move(name);
    if (debug && SUCCEEDED(_device.As(&_messages)))
    {
      // No clear value can be given beforehand when the background is only known by render().
      D3D12_MESSAGE_ID quiet[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE};
      D3D12_INFO_QUEUE_FILTER filter{};
      filter.DenyList.NumIDs = UINT(std::size(quiet));
      filter.DenyList.pIDList = quiet;
      _messages->AddStorageFilterEntries(&filter);
    }
    if (const auto result = _device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_fence)); FAILED(result))
      return failed("CreateFence", result);
    for (auto &slot : _slots)
    {
      if (const auto result = _device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)); FAILED(result))
        return failed("CreateCommandAllocator", result);
    }
    if (const auto result = _device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _slots[0].allocator.Get(), nullptr, IID_PPV_ARGS(&_commands)); FAILED(result))
      return failed("CreateCommandList", result);
    _commands->Close();

    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = 1;
    if (const auto result = _device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&_target_view)); FAILED(result))
      return failed("CreateDescriptorHeap", result);
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = textures_most;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (const auto result = _device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&_descriptors)); FAILED(result))
      return failed("CreateDescriptorHeap", result);
    _descriptor_size = _device->GetDescriptorHandleIncrementSize(heap.Type);
    for (UINT i = textures_most; i > 0; --i)
      _free_descriptors.push_back(i - 1);

    if (auto made = make_root(); !made)
      return made;
    return make_pipelines();
  }

  [[nodiscard]] std::string name() const override
  {
    return _name;
  }

  [[nodiscard]] d3d12_handles_t handles() const override
  {
    return {.device = _device.Get(), .queue = _queue.Get()};
  }

  result_t<buffer_t> create_buffer(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    // What a view of one can say.
    if (data.size() > UINT32_MAX)
      return std::unexpected("a buffer that is too large");
    if (auto begun = begin(); !begun)
      return std::unexpected(begun.error());
    auto staged = stage(data);
    if (!staged)
      return std::unexpected(staged.error());
    auto stored = place(data.size());
    if (!stored)
      return std::unexpected(stored.error());
    // The first copy turns the block from the common state it is in between submissions.
    _commands->CopyBufferRegion(stored->block->buffer.Get(), stored->at, staged->buffer, staged->offset, data.size());
    stored->block->written = true;
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, *stored);
    _buffer_bytes += data.size();
    return buffer_t{id};
  }

  result_t<buffer_t> create_transient(buffer_kind_t, std::span<const std::byte> data) override
  {
    if (data.empty())
      return std::unexpected("a buffer with nothing in it");
    if (data.size() > UINT32_MAX)
      return std::unexpected("a buffer that is too large");
    auto staged = stage(data);
    if (!staged)
      return std::unexpected(staged.error());
    const std::uint32_t id = ++_last_id;
    _buffers.emplace(id, stored_t{.address = staged->buffer->GetGPUVirtualAddress() + staged->offset, .size = data.size()});
    _slots[_current].transients.push_back(id);
    return buffer_t{id};
  }

  void destroy(buffer_t buffer) override
  {
    const auto it = _buffers.find(buffer.id);
    if (it == _buffers.end() || !it->second.block)
      return;
    _buffer_bytes -= it->second.size;
    _slots[_current].dead_buffers.push_back(it->second);
    _buffers.erase(it);
  }

  result_t<texture_t> create_texture(extent_t extent) override
  {
    if (_free_descriptors.empty())
      return std::unexpected("too many textures");
    auto texture = make_image(*_device.Get(), extent, DXGI_FORMAT_R8_UNORM, 1, D3D12_RESOURCE_FLAG_NONE, shown);
    if (!texture)
      return std::unexpected(texture.error());
    glyph_texture_t made{.texture = std::move(*texture), .descriptor = _free_descriptors.back(), .extent = extent};
    _free_descriptors.pop_back();
    auto at = _descriptors->GetCPUDescriptorHandleForHeapStart();
    at.ptr += SIZE_T(made.descriptor) * _descriptor_size;
    _device->CreateShaderResourceView(made.texture.Get(), nullptr, at);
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
    if (auto begun = begin(); !begun)
      return begun;
    const std::size_t width = std::size_t(region.width);
    const std::size_t height = std::size_t(region.height);
    const std::size_t pitch = (width + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~std::size_t(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    auto room = reserve(pitch * height, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    if (!room)
      return std::unexpected(room.error());
    for (std::size_t y = 0; y < height; ++y)
      std::memcpy(room->mapped + y * pitch, data.data() + y * width, width);
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = room->buffer;
    from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    from.PlacedFootprint = {room->offset, {DXGI_FORMAT_R8_UNORM, UINT(width), UINT(height), 1, UINT(pitch)}};
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = it->second.texture.Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const auto open = turned(to.pResource, shown, D3D12_RESOURCE_STATE_COPY_DEST);
    const auto close = turned(to.pResource, D3D12_RESOURCE_STATE_COPY_DEST, shown);
    _commands->ResourceBarrier(1, &open);
    _commands->CopyTextureRegion(&to, UINT(region.x), UINT(region.y), 0, &from, nullptr);
    _commands->ResourceBarrier(1, &close);
    return {};
  }

  void destroy(texture_t texture) override
  {
    const auto it = _textures.find(texture.id);
    if (it == _textures.end())
      return;
    _slots[_current].dead_textures.push_back(std::move(it->second));
    _textures.erase(it);
  }

  result_t<target_t> create_target(extent_t extent) override
  {
    auto samples = make_image(*_device.Get(), extent, target_format, target_samples, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (!samples)
      return std::unexpected(samples.error());
    auto picture = make_image(*_device.Get(), extent, target_format, 1, D3D12_RESOURCE_FLAG_NONE, shown);
    if (!picture)
      return std::unexpected(picture.error());
    const std::uint32_t id = ++_last_id;
    _canvases.emplace(id, std::make_shared<canvas_t>(std::move(*samples), std::move(*picture), extent));
    return target_t{id};
  }

  void destroy(target_t target) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return;
    _slots[_current].held.push_back(std::move(it->second));
    _canvases.erase(it);
  }

  [[nodiscard]] d3d12_view_t view(target_t target) const override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return {};
    // A reference to the picture alone, which leaves the samples to the target.
    const auto kept = std::make_shared<const ComPtr<ID3D12Resource>>(it->second->picture);
    return {.resource = kept->Get(), .keep = kept};
  }

  result_t<void> render(target_t target, const std::array<float, 4> &background, std::span<const scene_draw_t> scene, std::span<const draw_t> draws) override
  {
    if (!scene.empty())
      return std::unexpected("this backend draws no scenes yet");
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end())
      return std::unexpected("no such target");
    if (auto begun = begin(); !begun)
      return begun;
    auto &slot = _slots[_current];
    auto &canvas = *it->second;
    slot.held.push_back(it->second);

    _barriers.clear();
    for (const auto &block : _blocks)
    {
      if (std::exchange(block->written, false))
        _barriers.push_back(turned(block->buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER));
    }
    if (!_barriers.empty())
      _commands->ResourceBarrier(UINT(_barriers.size()), _barriers.data());

    // The commands take a copy of the view, so one place for it is enough.
    const auto view = _target_view->GetCPUDescriptorHandleForHeapStart();
    _device->CreateRenderTargetView(canvas.samples.Get(), nullptr, view);
    _commands->OMSetRenderTargets(1, &view, TRUE, nullptr);
    _commands->ClearRenderTargetView(view, clear_color(background).data(), 0, nullptr);
    const D3D12_VIEWPORT viewport{0, 0, float(canvas.extent.width), float(canvas.extent.height), 0, 1};
    const D3D12_RECT whole{0, 0, canvas.extent.width, canvas.extent.height};
    _commands->RSSetViewports(1, &viewport);
    _commands->RSSetScissorRects(1, &whole);
    _commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    _commands->SetDescriptorHeaps(1, _descriptors.GetAddressOf());
    _commands->SetGraphicsRootSignature(_root.Get());

    auto drawn = record(canvas, draws);

    const D3D12_RESOURCE_BARRIER resolve[] = {turned(canvas.samples.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE),
                                              turned(canvas.picture.Get(), shown, D3D12_RESOURCE_STATE_RESOLVE_DEST)};
    _commands->ResourceBarrier(UINT(std::size(resolve)), resolve);
    _commands->ResolveSubresource(canvas.picture.Get(), 0, canvas.samples.Get(), 0, target_format);
    const D3D12_RESOURCE_BARRIER back[] = {turned(canvas.samples.Get(), D3D12_RESOURCE_STATE_RESOLVE_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET), turned(canvas.picture.Get(), D3D12_RESOURCE_STATE_RESOLVE_DEST, shown)};
    _commands->ResourceBarrier(UINT(std::size(back)), back);
    canvas.drawn = true;
    // They were for this frame. What they are in lives until the GPU is through with the slot.
    for (const auto id : slot.transients)
      _buffers.erase(id);
    slot.transients.clear();
    auto sent = submit();
    return drawn ? sent : drawn;
  }

  result_t<std::vector<std::uint8_t>> read(target_t target) override
  {
    const auto it = _canvases.find(target.id);
    if (it == _canvases.end() || !it->second->drawn)
      return std::unexpected("a target nothing was drawn into");
    if (auto begun = begin(); !begun)
      return std::unexpected(begun.error());
    const auto &canvas = *it->second;
    const std::size_t row = std::size_t(canvas.extent.width) * 4;
    const std::size_t height = std::size_t(canvas.extent.height);
    const std::size_t pitch = (row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~std::size_t(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    auto copy = make_buffer(*_device.Get(), D3D12_HEAP_TYPE_READBACK, pitch * height);
    if (!copy)
      return std::unexpected(copy.error());
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = canvas.picture.Get();
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = copy->Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint = {0, {target_format, UINT(canvas.extent.width), UINT(height), 1, UINT(pitch)}};
    const auto open = turned(from.pResource, shown, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto close = turned(from.pResource, D3D12_RESOURCE_STATE_COPY_SOURCE, shown);
    _commands->ResourceBarrier(1, &open);
    _commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    _commands->ResourceBarrier(1, &close);
    if (auto sent = submit(); !sent)
      return std::unexpected(sent.error());
    if (auto waited = wait(_last_fence); !waited)
      return std::unexpected(waited.error());
    void *mapped = nullptr;
    if (const auto result = (*copy)->Map(0, nullptr, &mapped); FAILED(result))
      return failed("Map", result);
    std::vector<std::uint8_t> out(row * height);
    for (std::size_t y = 0; y < height; ++y)
      std::memcpy(out.data() + y * row, static_cast<const std::byte *>(mapped) + y * pitch, row);
    const D3D12_RANGE nothing{};
    (*copy)->Unmap(0, &nothing);
    return out;
  }

  [[nodiscard]] stats_t stats() const override
  {
    return {.buffer_bytes = _buffer_bytes, .buffers = std::uint32_t(_buffers.size()), .memory_blocks = std::uint32_t(_blocks.size())};
  }

private:
  result_t<void> record(const canvas_t &canvas, std::span<const draw_t> draws)
  {
    constexpr UINT strides[] = {sizeof(fill_vertex_t), sizeof(line_segment_t), sizeof(glyph_t)};
    auto &commands = *_commands.Get();
    std::optional<draw_type_t> bound;
    buffer_t vertices;
    buffer_t indices;
    texture_t texture;
    for (const auto &draw : draws)
    {
      if (draw.count == 0)
        continue;
      // The type says how far apart the vertices are, so it goes with the buffer.
      const bool other_type = bound != draw.type;
      if (other_type)
      {
        commands.SetPipelineState(_pipelines[std::size_t(draw.type)].Get());
        bound = draw.type;
      }
      if (other_type || vertices != draw.vertices)
      {
        const auto found = _buffers.find(draw.vertices.id);
        if (found == _buffers.end())
          return std::unexpected("a draw from a buffer that is not there");
        const D3D12_VERTEX_BUFFER_VIEW view{found->second.address, UINT(found->second.size), strides[std::size_t(draw.type)]};
        commands.IASetVertexBuffers(0, 1, &view);
        vertices = draw.vertices;
      }
      if (draw.type == draw_type_t::fill && indices != draw.indices)
      {
        const auto found = _buffers.find(draw.indices.id);
        if (found == _buffers.end())
          return std::unexpected("a fill with no indices");
        const D3D12_INDEX_BUFFER_VIEW view{found->second.address, UINT(found->second.size), DXGI_FORMAT_R32_UINT};
        commands.IASetIndexBuffer(&view);
        indices = draw.indices;
      }
      if (draw.type == draw_type_t::glyph && (!texture || texture.id != draw.texture.id))
      {
        const auto found = _textures.find(draw.texture.id);
        if (found == _textures.end())
          return std::unexpected("glyphs with no texture");
        auto at = _descriptors->GetGPUDescriptorHandleForHeapStart();
        at.ptr += UINT64(found->second.descriptor) * _descriptor_size;
        commands.SetGraphicsRootDescriptorTable(1, at);
        texture = draw.texture;
      }
      auto constants = draw.constants;
      constants.target[0] = float(canvas.extent.width);
      constants.target[1] = float(canvas.extent.height);
      commands.SetGraphicsRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
      if (draw.type == draw_type_t::fill)
        commands.DrawIndexedInstanced(draw.count, 1, draw.first, 0, 0);
      else
        commands.DrawInstanced(6, draw.count, 0, draw.first);
    }
    return {};
  }

  // ---- submissions

  // Starts recording the slot, unless it is. submit() left it empty and free to use.
  result_t<void> begin()
  {
    if (_recording)
      return {};
    auto &slot = _slots[_current];
    if (const auto result = slot.allocator->Reset(); FAILED(result))
      return lost("ID3D12CommandAllocator::Reset", result);
    if (const auto result = _commands->Reset(slot.allocator.Get(), nullptr); FAILED(result))
      return lost("ID3D12GraphicsCommandList::Reset", result);
    _recording = true;
    return {};
  }

  result_t<void> submit()
  {
    _recording = false;
    // Once submitted, every buffer is in the common state again.
    for (const auto &block : _blocks)
      block->written = false;
    if (const auto result = _commands->Close(); FAILED(result))
    {
      print();
      return lost("ID3D12GraphicsCommandList::Close", result);
    }
    ID3D12CommandList *const lists[] = {_commands.Get()};
    _queue->ExecuteCommandLists(1, lists);
    if (const auto result = _queue->Signal(_fence.Get(), ++_last_fence); FAILED(result))
      return lost("ID3D12CommandQueue::Signal", result);
    _slots[_current].fence = _last_fence;
    _current = (_current + 1) % std::size(_slots);
    // The next slot is emptied now rather than when it is begun: destroy() puts things in it from
    // here on, and those have to wait for the submission just made.
    auto &next = _slots[_current];
    auto waited = wait(next.fence);
    if (waited)
      empty(next);
    print();
    return waited;
  }

  // The fence of a device that is gone has the largest value there is.
  result_t<void> wait(UINT64 value)
  {
    if (_fence->GetCompletedValue() < value)
    {
      // With no event it returns when the value is reached.
      if (const auto result = _fence->SetEventOnCompletion(value, nullptr); FAILED(result))
        return lost("ID3D12Fence::SetEventOnCompletion", result);
    }
    if (_fence->GetCompletedValue() == UINT64_MAX)
      return lost("the Direct3D 12 device", DXGI_ERROR_DEVICE_REMOVED);
    return {};
  }

  // Why the device is gone says more than that it is.
  std::unexpected<std::string> lost(const char *what, HRESULT result) const
  {
    const auto reason = _device->GetDeviceRemovedReason();
    return failed(what, FAILED(reason) ? reason : result);
  }

  void empty(slot_t &slot)
  {
    for (auto &buffer : slot.dead_buffers)
      free_now(buffer);
    slot.dead_buffers.clear();
    for (auto &texture : slot.dead_textures)
      _free_descriptors.push_back(texture.descriptor);
    slot.dead_textures.clear();
    slot.held.clear();
    // A burst of tiles leaves arenas a quiet map has no use for.
    if (slot.arenas.size() > 1)
      slot.arenas.resize(1);
    for (auto &arena : slot.arenas)
      arena.used = 0;
  }

  void print() const
  {
    print_messages<D3D12_MESSAGE>(_messages.Get(), "d3d12", D3D12_MESSAGE_SEVERITY_WARNING);
  }

  // ---- memory

  result_t<slice_t> reserve(std::uint64_t size, std::uint64_t alignment)
  {
    auto &slot = _slots[_current];
    for (auto &arena : slot.arenas)
    {
      const std::uint64_t offset = (arena.used + alignment - 1) & ~(alignment - 1);
      if (offset + size > arena.size)
        continue;
      arena.used = offset + size;
      return slice_t{arena.buffer.Get(), offset, arena.mapped + offset};
    }
    arena_t arena{.size = std::max(size, arena_size), .used = size};
    auto buffer = make_buffer(*_device.Get(), D3D12_HEAP_TYPE_UPLOAD, arena.size);
    if (!buffer)
      return std::unexpected(buffer.error());
    arena.buffer = std::move(*buffer);
    const D3D12_RANGE nothing{}; // that the CPU reads
    void *mapped = nullptr;
    if (const auto result = arena.buffer->Map(0, &nothing, &mapped); FAILED(result))
      return failed("Map", result);
    arena.mapped = static_cast<std::byte *>(mapped);
    slot.arenas.push_back(arena);
    return slice_t{arena.buffer.Get(), 0, arena.mapped};
  }

  result_t<slice_t> stage(std::span<const std::byte> data)
  {
    auto room = reserve(data.size(), 16);
    if (room)
      std::memcpy(room->mapped, data.data(), data.size());
    return room;
  }

  result_t<stored_t> place(std::uint64_t size)
  {
    const auto in = [&](block_t &block) -> std::optional<stored_t>
    {
      const auto at = block.ranges.allocate(size, 16);
      if (!at)
        return std::nullopt;
      return stored_t{.address = block.buffer->GetGPUVirtualAddress() + *at, .size = size, .block = &block, .at = *at};
    };
    for (const auto &block : _blocks)
    {
      if (auto stored = in(*block))
        return *stored;
    }
    const std::uint64_t whole = std::max(size, block_size);
    auto buffer = make_buffer(*_device.Get(), D3D12_HEAP_TYPE_DEFAULT, whole);
    if (!buffer)
      return std::unexpected(buffer.error());
    _blocks.push_back(std::make_unique<block_t>(block_t{.buffer = std::move(*buffer), .ranges = range_allocator_t(whole)}));
    return *in(*_blocks.back());
  }

  void free_now(const stored_t &stored)
  {
    stored.block->ranges.free(stored.at);
    // One empty block is kept, so that a tile that comes and goes does not take the driver along.
    if (stored.block->ranges.empty() && std::ranges::count_if(_blocks, [](const auto &b) { return b->ranges.empty(); }) > 1)
      std::erase_if(_blocks, [&](const auto &b) { return b.get() == stored.block; });
  }

  // ---- what is made once

  result_t<void> make_root()
  {
    D3D12_DESCRIPTOR_RANGE glyphs{};
    glyphs.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    glyphs.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants.Num32BitValues = sizeof(constants_t) / 4;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &glyphs};
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC info{};
    info.NumParameters = UINT(std::size(parameters));
    info.pParameters = parameters;
    info.NumStaticSamplers = 1;
    info.pStaticSamplers = &sampler;
    info.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> bytes;
    if (const auto result = library().serialize(&info, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, nullptr); FAILED(result))
      return failed("D3D12SerializeRootSignature", result);
    if (const auto result = _device->CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(), IID_PPV_ARGS(&_root)); FAILED(result))
      return failed("CreateRootSignature", result);
    return {};
  }

  result_t<void> make_pipelines()
  {
    constexpr auto vertex = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
    constexpr auto instance = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
    const D3D12_INPUT_ELEMENT_DESC fill[] = {{"POSITION", 0, DXGI_FORMAT_R16G16_SINT, 0, 0, vertex, 0}};
    const D3D12_INPUT_ELEMENT_DESC line[] = {
      {"ENDS", 0, DXGI_FORMAT_R16G16B16A16_SINT, 0, 0, instance, 1},
      {"ALONG", 0, DXGI_FORMAT_R32_FLOAT, 0, offsetof(line_segment_t, along), instance, 1},
    };
    const D3D12_INPUT_ELEMENT_DESC glyph[] = {
      {"PEN", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, instance, 1},
      {"BOX", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(glyph_t, box), instance, 1},
      {"TEXELS", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, offsetof(glyph_t, texels), instance, 1},
      {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(glyph_t, color), instance, 1},
      {"GROW", 0, DXGI_FORMAT_R32_FLOAT, 0, offsetof(glyph_t, grow), instance, 1},
    };
    if (auto made = make_pipeline(draw_type_t::fill, shaders::fill_vertex_dxbc, shaders::fill_fragment_dxbc, fill); !made)
      return made;
    if (auto made = make_pipeline(draw_type_t::line, shaders::line_vertex_dxbc, shaders::line_fragment_dxbc, line); !made)
      return made;
    return make_pipeline(draw_type_t::glyph, shaders::glyph_vertex_dxbc, shaders::glyph_fragment_dxbc, glyph);
  }

  result_t<void> make_pipeline(draw_type_t type, std::span<const std::uint32_t> vertex, std::span<const std::uint32_t> fragment, std::span<const D3D12_INPUT_ELEMENT_DESC> attributes)
  {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC info{};
    info.pRootSignature = _root.Get();
    info.VS = {vertex.data(), vertex.size_bytes()};
    info.PS = {fragment.data(), fragment.size_bytes()};
    // Colour is premultiplied and linear; the sRGB format encodes it.
    auto &over = info.BlendState.RenderTarget[0];
    over.BlendEnable = TRUE;
    over.SrcBlend = over.SrcBlendAlpha = D3D12_BLEND_ONE;
    over.DestBlend = over.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    over.BlendOp = over.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    over.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    info.SampleMask = UINT_MAX;
    info.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    info.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    info.RasterizerState.DepthClipEnable = TRUE;
    info.InputLayout = {attributes.data(), UINT(attributes.size())};
    info.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    info.NumRenderTargets = 1;
    info.RTVFormats[0] = target_format;
    info.SampleDesc.Count = target_samples;
    if (const auto result = _device->CreateGraphicsPipelineState(&info, IID_PPV_ARGS(&_pipelines[std::size_t(type)])); FAILED(result))
      return failed("CreateGraphicsPipelineState", result);
    return {};
  }

  ComPtr<ID3D12Device> _device;
  ComPtr<ID3D12CommandQueue> _queue;
  ComPtr<ID3D12InfoQueue> _messages;
  std::string _name;

  ComPtr<ID3D12Fence> _fence;
  UINT64 _last_fence = 0;
  ComPtr<ID3D12GraphicsCommandList> _commands;
  slot_t _slots[3];
  std::size_t _current = 0;
  bool _recording = false;

  std::uint32_t _last_id = 0;
  std::unordered_map<std::uint32_t, stored_t> _buffers;
  std::unordered_map<std::uint32_t, glyph_texture_t> _textures;
  std::unordered_map<std::uint32_t, std::shared_ptr<canvas_t>> _canvases;
  std::vector<std::unique_ptr<block_t>> _blocks;
  std::uint64_t _buffer_bytes = 0;
  std::vector<D3D12_RESOURCE_BARRIER> _barriers; // kept for its room

  ComPtr<ID3D12DescriptorHeap> _target_view;
  ComPtr<ID3D12DescriptorHeap> _descriptors;
  UINT _descriptor_size = 0;
  std::vector<UINT> _free_descriptors;
  ComPtr<ID3D12RootSignature> _root;
  ComPtr<ID3D12PipelineState> _pipelines[3];
};

result_t<std::unique_ptr<d3d12_device_t>> open_on(ComPtr<ID3D12Device> device, ComPtr<ID3D12CommandQueue> queue, IDXGIAdapter1 *adapter, bool debug)
{
  DXGI_ADAPTER_DESC1 description{};
  if (adapter)
    adapter->GetDesc1(&description);
  auto made = std::make_unique<d3d12_impl_t>(std::move(device), std::move(queue));
  if (auto opened = made->open("d3d12: " + narrow(description.Description), debug); !opened)
    return std::unexpected(opened.error());
  return made;
}

// It is for the whole process, and turned on after a device was made it takes that device away. So
// it is asked for once, before the first of ours.
bool debug_layer()
{
  static const bool on = []
  {
    if (!asked_for("TESSERA_D3D_DEBUG"))
      return false;
    ComPtr<ID3D12Debug> debug;
    if (!library().get_debug || FAILED(library().get_debug(IID_PPV_ARGS(&debug))))
    {
      std::fprintf(stderr, "tessera: the Direct3D 12 debug layer is not installed, so nothing is validated\n");
      return false;
    }
    debug->EnableDebugLayer();
    return true;
  }();
  return on;
}
} // namespace

result_t<std::unique_ptr<d3d12_device_t>> create_d3d12_device()
{
  const auto &from = library();
  if (!from.create_device || !from.serialize || !from.create_factory)
    return std::unexpected("no Direct3D 12 on this system");
  const bool debug = debug_layer();
  ComPtr<IDXGIFactory4> factory;
  if (const auto result = from.create_factory(0, IID_PPV_ARGS(&factory)); FAILED(result))
    return failed("CreateDXGIFactory2", result);

  ComPtr<ID3D12Device> device;
  ComPtr<IDXGIAdapter1> adapter;
  HRESULT result = E_FAIL;
  const auto attempt = [&] { return SUCCEEDED(result = from.create_device(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))); };
  if (!asked_for("TESSERA_D3D12_WARP"))
  {
    // The fastest first, where DXGI can say which that is.
    ComPtr<IDXGIFactory6> ranked;
    factory.As(&ranked);
    for (UINT i = 0; !device; ++i)
    {
      const auto found = ranked ? ranked->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf())) : factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf());
      if (FAILED(found))
        break;
      DXGI_ADAPTER_DESC1 description{};
      adapter->GetDesc1(&description);
      if ((description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0)
        attempt();
    }
  }
  if (!device)
  {
    if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf()))) || !attempt())
      return failed("D3D12CreateDevice", result);
  }
  D3D12_COMMAND_QUEUE_DESC info{};
  info.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  ComPtr<ID3D12CommandQueue> queue;
  if (const auto made = device->CreateCommandQueue(&info, IID_PPV_ARGS(&queue)); FAILED(made))
    return failed("CreateCommandQueue", made);
  return open_on(std::move(device), std::move(queue), adapter.Get(), debug);
}

result_t<std::unique_ptr<d3d12_device_t>> create_d3d12_device(const d3d12_handles_t &shared)
{
  if (!shared.device || !shared.queue)
    return std::unexpected("d3d12_handles_t is incomplete");
  const auto &from = library();
  if (!from.serialize)
    return std::unexpected("no Direct3D 12 on this system");
  ComPtr<ID3D12Device> device(static_cast<ID3D12Device *>(shared.device));
  ComPtr<ID3D12CommandQueue> queue(static_cast<ID3D12CommandQueue *>(shared.queue));
  if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
    return std::unexpected("the queue is not a direct one");
  // Only for its name.
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter1> adapter;
  if (from.create_factory && SUCCEEDED(from.create_factory(0, IID_PPV_ARGS(&factory))))
    factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter));
  return open_on(std::move(device), std::move(queue), adapter.Get(), false);
}
} // namespace tessera::gpu
