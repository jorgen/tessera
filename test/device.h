#pragma once

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "tessera/gpu/api.h"

// Runs `test` on a device of every API of this build, and says which has none. TESSERA_API picks one.
template <typename Function>
void on_each_device(Function &&test)
{
  const auto only = tessera::gpu::api_from_environment();
  for (const auto api : tessera::gpu::built_apis())
  {
    if (only != tessera::gpu::api_t::automatic && only != api)
      continue;
    auto device = tessera::gpu::create_device(api);
    const std::string name(tessera::gpu::name_of(api));
    CAPTURE(name);
    if (device)
      test(**device);
    else
      MESSAGE(name << " skipped, with no device: " << device.error());
  }
}
