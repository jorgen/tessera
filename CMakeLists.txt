cmake_minimum_required(VERSION 3.30)
project(tessera VERSION 0.0.1 DESCRIPTION "OpenStreetMap vector tiles on the GPU, on the vio event loop" LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TESSERA_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
option(TESSERA_BUILD_VIEWER "Build the viewer, which brings in vui for its window" ${PROJECT_IS_TOP_LEVEL})
option(TESSERA_FETCH_SLANG "Fetch a prebuilt slangc for the tessera_shaders target" OFF)

set(CMDEP_TAG 756bee3072d1bf67e179b62a9635cdcdef5931e7)
include(FetchContent)
FetchContent_Declare(cmake-dep
    GIT_REPOSITORY https://github.com/jorgen/cmake-dep.git
    GIT_TAG ${CMDEP_TAG}
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/cmake-dep-${CMDEP_TAG}")
FetchContent_MakeAvailable(cmake-dep)
list(APPEND CMAKE_MODULE_PATH "${cmake-dep_SOURCE_DIR}/cmake")
include(CmDepMain)

set(CMDEP_PACKAGES_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/3rdPartyPackages.cmake")
CmDepFetch()
include(cmake/Build3rdParty.cmake)
Build3rdParty()

if(MSVC)
    add_compile_options(/utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

# The GPU layer: buffers, textures, targets and lists of draws. It knows nothing of maps' data and
# links nothing: Vulkan, GL and Direct3D are opened at run time.
set(TESSERA_GPU_SOURCES src/gpu_api.cpp src/range_allocator.cpp)
if(EMSCRIPTEN)
    list(APPEND TESSERA_GPU_SOURCES src/gpu_webgpu.cpp)
else()
    list(APPEND TESSERA_GPU_SOURCES src/gpu_vulkan.cpp src/gpu_gl.cpp)
    if(WIN32)
        list(APPEND TESSERA_GPU_SOURCES src/gpu_d3d11.cpp src/gpu_d3d12.cpp)
    elseif(APPLE)
        enable_language(OBJCXX)
        list(APPEND TESSERA_GPU_SOURCES src/gpu_metal.mm)
        set_source_files_properties(src/gpu_metal.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    endif()
endif()
add_library(tessera_gpu STATIC ${TESSERA_GPU_SOURCES})
add_library(tessera::gpu ALIAS tessera_gpu)
target_include_directories(tessera_gpu PUBLIC src)
target_include_directories(tessera_gpu SYSTEM PRIVATE "${vulkan_headers_SOURCE_DIR}/include")
target_link_libraries(tessera_gpu PRIVATE ${CMAKE_DL_LIBS})
if(APPLE AND NOT EMSCRIPTEN)
    # Metal gives a program its default device only if CoreGraphics is linked too.
    target_link_libraries(tessera_gpu PRIVATE "-framework Metal" "-framework Foundation" "-framework CoreGraphics")
endif()

add_library(tessera STATIC
    src/view.cpp src/quadtree.cpp src/mvt.cpp src/style.cpp src/geometry.cpp src/shore.cpp src/text.cpp src/labels.cpp src/source.cpp src/map.cpp)
add_library(tessera::tessera ALIAS tessera)
target_link_libraries(tessera PUBLIC tessera_gpu vio PRIVATE tessera_freetype tessera_harfbuzz)
target_include_directories(tessera SYSTEM PRIVATE "${earcut_SOURCE_DIR}/include")

foreach(target tessera_gpu tessera)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    endif()
endforeach()

add_executable(tessera_snapshot examples/snapshot.cpp)
target_link_libraries(tessera_snapshot PRIVATE tessera)
if(TESSERA_BUILD_VIEWER)
    add_executable(tessera_viewer examples/viewer.cpp examples/viewer_gpu.cpp)
    target_link_libraries(tessera_viewer PRIVATE tessera vui::vui vui::ui)
endif()

if(TESSERA_BUILD_TESTS)
    enable_testing()
    add_executable(tessera_tests test/main.cpp test/test_quadtree.cpp test/test_mvt.cpp test/test_geometry.cpp test/test_labels.cpp test/test_gpu.cpp test/test_map.cpp)
    target_include_directories(tessera_tests PRIVATE "${doctest_SOURCE_DIR}")
    target_link_libraries(tessera_tests PRIVATE tessera)
    target_compile_definitions(tessera_tests PRIVATE DOCTEST_CONFIG_USE_STD_HEADERS)
    add_test(NAME tessera_tests COMMAND tessera_tests)
endif()

# The SPIR-V is committed; only someone who changes the shader needs slangc.
if(TESSERA_FETCH_SLANG)
    file(GLOB TESSERA_SLANG_DIRS "${slang_SOURCE_DIR}/bin" "${slang_SOURCE_DIR}/*/bin")
    find_program(TESSERA_SLANGC slangc PATHS ${TESSERA_SLANG_DIRS} NO_DEFAULT_PATH REQUIRED)
else()
    find_program(TESSERA_SLANGC slangc)
endif()
if(TESSERA_SLANGC)
    set(shader_dir ${CMAKE_CURRENT_BINARY_DIR}/shaders)
    set(shader_source ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/map.slang)
    set(shader_headers ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders)
    set(entries fill_vertex fill_fragment line_vertex line_fragment glyph_vertex glyph_fragment)
    set(commands)
    set(all_entries)
    foreach(kind spv glsl dxbc)
        set(${kind}_files)
    endforeach()
    foreach(entry IN LISTS entries)
        string(REGEX REPLACE ".*_" "" stage ${entry})
        list(APPEND all_entries -entry ${entry} -stage ${stage})
        list(APPEND commands
            COMMAND ${TESSERA_SLANGC} ${shader_source} -DTESSERA_VERTEX_ID=SV_VulkanVertexID -target spirv -profile spirv_1_0 -entry ${entry} -stage ${stage} -o ${shader_dir}/${entry}.spv
            COMMAND ${TESSERA_SLANGC} ${shader_source} -target glsl -entry ${entry} -stage ${stage} -o ${shader_dir}/${entry}.glsl)
        # Direct3D bytecode is made by fxc, which only Windows has: elsewhere map_dxbc.h is left as it is.
        if(CMAKE_HOST_WIN32)
            list(APPEND commands COMMAND ${TESSERA_SLANGC} ${shader_source} -DTESSERA_CLIP_Y_UP -target dxbc -profile sm_5_0 -entry ${entry} -stage ${stage} -o ${shader_dir}/${entry}.dxbc)
        endif()
        foreach(kind spv glsl dxbc)
            list(APPEND ${kind}_files ${shader_dir}/${entry}.${kind})
        endforeach()
    endforeach()
    list(TRANSFORM entries APPEND _dxbc OUTPUT_VARIABLE dxbc_entries)
    foreach(list_name entries dxbc_entries spv_files glsl_files dxbc_files)
        list(JOIN ${list_name} "$<SEMICOLON>" ${list_name})
    endforeach()
    if(CMAKE_HOST_WIN32)
        list(APPEND commands COMMAND ${CMAKE_COMMAND} -DOUTPUT=${shader_headers}/map_dxbc.h "-DCOMPILER=slangc and fxc from map.slang"
            "-DNAMES=${dxbc_entries}" "-DFILES=${dxbc_files}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_spirv.cmake)
    endif()
    add_custom_target(tessera_shaders
        COMMAND ${CMAKE_COMMAND} -E make_directory ${shader_dir}
        ${commands}
        COMMAND ${TESSERA_SLANGC} ${shader_source} -DTESSERA_CLIP_Y_UP -target metal ${all_entries} -o ${shader_dir}/map.metal
        COMMAND ${TESSERA_SLANGC} ${shader_source} -DTESSERA_CLIP_Y_UP -target wgsl ${all_entries} -o ${shader_dir}/map.wgsl
        COMMAND ${CMAKE_COMMAND} -DOUTPUT=${shader_headers}/map_spirv.h "-DCOMPILER=slangc from map.slang"
                "-DNAMES=${entries}" "-DFILES=${spv_files}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_spirv.cmake
        COMMAND ${CMAKE_COMMAND} -DOUTPUT=${shader_headers}/map_glsl.h "-DNAMES=${entries}" "-DFILES=${glsl_files}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_glsl.cmake
        COMMAND ${CMAKE_COMMAND} -DOUTPUT=${shader_headers}/map_msl.h -DINPUT=${shader_dir}/map.metal -DNAME=map_msl -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake
        COMMAND ${CMAKE_COMMAND} -DOUTPUT=${shader_headers}/map_wgsl.h -DINPUT=${shader_dir}/map.wgsl -DNAME=map_wgsl -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake
        COMMENT "Compiling the map shaders with slangc"
        VERBATIM)
endif()
