# Dependencies, included by CmDepFetch (and by `cmdep` in script mode). To build against a checkout
# instead of a pin: -DCMDEP_SOURCE_DIR_VIO=<dir>, -DCMDEP_SOURCE_DIR_VUI=<dir>.

# The event loop, coroutines, HTTPS and thread pool. The pin vui uses.
CmDepFetchGit(vio fbb4568
    https://github.com/jorgen/vio.git
    fbb45685cd3d0c3118e9febadb230d8bf72fe5d4
    SHA256=c9068d1ace4e91ac4097bf9acaf1e33e240239e8429d1c0662ef041214bbc95d)

# Declarations only: the loader is opened at run time, so no Vulkan SDK is needed.
CmDepFetchPackage(vulkan_headers 1.4.350.1
    https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.350.1.tar.gz
    SHA256=6d1bb65e49520344cc0a48af3dc02e993781efff14c7ebdcb8ae9fa23ddf7e83)

# Polygon triangulation, header only.
CmDepFetchPackage(earcut 3.2.5
    https://github.com/mapbox/earcut.hpp/archive/refs/tags/v3.2.5.tar.gz
    SHA256=a463486e007fe52ec75d7a4b319c26f6e1646865e15353f56804f32acde32522)

# Labels: HarfBuzz shapes, FreeType makes the distance fields. The versions vui uses.
CmDepFetchPackage(freetype 2.15.0
    https://github.com/freetype/freetype/archive/refs/tags/VER-2-15-0.tar.gz
    SHA256=87c7f1f8699b91e89f773f7dcfa505b044e1dae67f62a55d4e29c3afdcac4fb8)
CmDepFetchPackage(harfbuzz 15.1.0
    https://github.com/harfbuzz/harfbuzz/releases/download/15.1.0/harfbuzz-15.1.0.tar.xz
    SHA256=0fc7c565443a5f4be7da65ac5ee5bd737d9b158dc908708b7689a0a5796b0c8d)

# The viewer's window and controls. The library does not use it.
if(TESSERA_BUILD_VIEWER)
    CmDepFetchGit(vui 2577ac1
        https://github.com/jorgen/vui.git
        2577ac185ff528f6f36fc6c1d844478c14145f2e
        SHA256=9dd343eb81c6d938097ac5fd03a99ad3d99bc54c708142478bb586778e521edf)
endif()

# Point clouds, for heights. It is under the AGPL, which this is not: so only where it is asked for.
if(TESSERA_DEWFALL)
    CmDepFetchGit(dewfall 2997b54
        https://github.com/jorgen/dewfall.git
        2997b5444d7dd461a4107ffe96597691b2c4b932
        SHA256=d0f66a669ec0b4e628c3c2902ef20fea27b6f0f2d2d83a1907c746d083d306b1)
endif()

# Unpacks and packs for tessera_heights. The map itself does with FreeType's zlib.
if(TESSERA_BUILD_TOOLS)
    CmDepFetchPackage(libdeflate 1.27
        https://github.com/ebiggers/libdeflate/archive/refs/tags/v1.27.tar.gz
        SHA256=ba2050017be82bac2b18b0bb0e27f1991fc2365cbe5ad5582e05371c617ab1cb)
endif()

# webgpu.h in a browser, over navigator.gpu: Dawn's package, the release vui uses.
if(EMSCRIPTEN)
    CmDepFetchPackage(emdawnwebgpu v20261105.214757
        https://github.com/google/dawn/releases/download/v20261105.214757/emdawnwebgpu_pkg-v20261105.214757.zip
        SHA256=a6295de2d97473924952f8d09888c08165d753d2ec118622c5303e4fc6d7de7b)
endif()

if(TESSERA_BUILD_TESTS)
    CmDepFetchPackage(doctest v2.4.12
        https://github.com/doctest/doctest/archive/refs/tags/v2.4.12.tar.gz
        SHA256=73381c7aa4dee704bd935609668cf41880ea7f19fa0504a200e13b74999c2d70)
endif()

# slangc, prebuilt, for the tessera_shaders target only.
if(TESSERA_FETCH_SLANG)
    set(_slang_base https://github.com/shader-slang/slang/releases/download/v2026.21/slang-2026.21)
    if(CMAKE_HOST_WIN32)
        CmDepFetchPackage(slang 2026.21 ${_slang_base}-windows-x86_64.tar.gz
            SHA256=d2f4a1547f38d050aa87168bfd7379ad71aaa0a063c317ab6f727e9d8d901628)
    elseif(CMAKE_HOST_APPLE)
        CmDepFetchPackage(slang 2026.21 ${_slang_base}-macos-aarch64.tar.gz
            SHA256=c3d3c959ba3e0c8fdb6c2a5cf6a471ed097ed19c41820af9fb21625779794fb2)
    else()
        CmDepFetchPackage(slang 2026.21 ${_slang_base}-linux-x86_64-glibc-2.27.tar.gz
            SHA256=1b75315dabc97bab349449502c2e64faaa849360c17d9fdf709c0628ad5365ac)
    endif()
endif()
