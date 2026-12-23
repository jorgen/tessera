#pragma once

// What the two Direct3D backends share. Private to them.

#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace tessera::gpu::d3d
{
using Microsoft::WRL::ComPtr;

constexpr DXGI_FORMAT target_format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
constexpr UINT target_samples = 4;
constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;

inline std::unexpected<std::string> failed(const char *what, HRESULT result)
{
  char code[16];
  std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(result));
  return std::unexpected(std::string(what) + " failed: HRESULT " + code);
}

inline bool asked_for(const char *name)
{
  const char *value = std::getenv(name);
  return value && std::string_view(value) == "1";
}

template <typename Function>
Function load(HMODULE library, const char *name)
{
  return library ? reinterpret_cast<Function>(reinterpret_cast<void *>(GetProcAddress(library, name))) : nullptr;
}

inline std::string narrow(const wchar_t *wide)
{
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  std::string out(std::size_t(bytes > 0 ? bytes : 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), bytes, nullptr, nullptr);
  out.pop_back(); // the terminator
  return out;
}

// A background, sRGB with straight alpha, as what is blended onto it is: linear and premultiplied.
inline std::array<float, 4> clear_color(const std::array<float, 4> &background)
{
  const auto linear = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
  return {linear(background[0]) * background[3], linear(background[1]) * background[3], linear(background[2]) * background[3], background[3]};
}

// What the debug layer has said since it was last asked, on stderr: by itself it only tells a
// debugger. `Message` is D3D11_MESSAGE or D3D12_MESSAGE, whose severities count down to the worst.
template <typename Message, typename Queue>
void print_messages(Queue *queue, const char *api, int least_severity)
{
  if (!queue)
    return;
  const UINT64 count = queue->GetNumStoredMessages();
  for (UINT64 i = 0; i < count; ++i)
  {
    SIZE_T size = 0;
    queue->GetMessage(i, nullptr, &size);
    std::vector<std::max_align_t> room(size / sizeof(std::max_align_t) + 1);
    auto *message = reinterpret_cast<Message *>(room.data());
    if (SUCCEEDED(queue->GetMessage(i, message, &size)) && int(message->Severity) <= least_severity)
      std::fprintf(stderr, "tessera: %s debug layer: %.*s\n", api, int(message->DescriptionByteLength), message->pDescription);
  }
  queue->ClearStoredMessages();
}
} // namespace tessera::gpu::d3d
