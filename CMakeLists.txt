cmake_minimum_required(VERSION 3.30)
project(tessera VERSION 0.0.1 DESCRIPTION "OpenStreetMap vector tiles on the GPU, on the vio event loop" LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# CMake's RelWithDebInfo has MSVC inline only what says `inline`: not earcut's templates, nor small
# functions of our own. A tile takes 7 % less with what Release does.
if(MSVC)
    string(REPLACE "/Ob1" "/Ob2" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
    string(REPLACE "/Ob1" "/Ob2" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
    # An incremental link has left out a library that had changed, without a word.
    string(REPLACE "/INCREMENTAL" "/INCREMENTAL:NO" CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO "${CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO}")
endif()

option(TESSERA_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
option(TESSERA_BUILD_VIEWER "Build the viewer, which brings in vui for its window" ${PROJECT_IS_TOP_LEVEL})
option(TESSERA_BUILD_TOOLS "Build tessera_heights, which makes tiles of heights" ${PROJECT_IS_TOP_LEVEL})
option(TESSERA_DEWFALL "Heights out of a point cloud, by dewfall: what links tessera_dewfall is under the AGPL" OFF)
set(TESSERA_WEB_HEIGHTS "" CACHE STRING "Where the page finds a file of tessera_heights; empty for the world's heights alone")
option(TESSERA_FETCH_SLANG "Fetch a prebuilt slangc for the tessera_shaders target" OFF)
if(EMSCRIPTEN)
    set(TESSERA_BUILD_TOOLS OFF)
endif()

set(CMDEP_TAG bebc0c5c7084ef973c4540beff8e00a967cb2a6d)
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
    find_file(TESSERA_EMDAWNWEBGPU_PORT emdawnwebgpu.port.py
        PATHS "${emdawnwebgpu_SOURCE_DIR}" "${emdawnwebgpu_SOURCE_DIR}/emdawnwebgpu_pkg"
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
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
if(EMSCRIPTEN)
    target_compile_options(tessera_gpu PUBLIC "--use-port=${TESSERA_EMDAWNWEBGPU_PORT}")
    target_link_options(tessera_gpu PUBLIC "--use-port=${TESSERA_EMDAWNWEBGPU_PORT}")
elseif(APPLE)
    # Metal gives a program its default device only if CoreGraphics is linked too.
    target_link_libraries(tessera_gpu PRIVATE "-framework Metal" "-framework Foundation" "-framework CoreGraphics")
endif()

add_library(tessera STATIC
    src/view.cpp src/quadtree.cpp src/mvt.cpp src/style.cpp src/geometry.cpp src/shore.cpp src/distance_field.cpp src/text.cpp src/labels.cpp src/source.cpp src/pmtiles.cpp src/archive.cpp src/utm.cpp src/ground.cpp src/relief.cpp src/roof.cpp src/terrain.cpp src/relief_store.cpp src/map.cpp)
add_library(tessera::tessera ALIAS tessera)
target_link_libraries(tessera PUBLIC tessera_gpu vio PRIVATE vio_objstore tessera_freetype tessera_harfbuzz)
if(EMSCRIPTEN)
    target_sources(tessera PRIVATE src/tile_workers.cpp)
endif()
target_include_directories(tessera SYSTEM PRIVATE "${earcut_SOURCE_DIR}/include")

set(TESSERA_DEWFALL_TARGET)
if(TESSERA_DEWFALL)
    set(TESSERA_DEWFALL_TARGET tessera_dewfall)
    add_library(tessera_dewfall STATIC src/dewfall/dew_survey.cpp)
    add_library(tessera::dewfall ALIAS tessera_dewfall)
    target_link_libraries(tessera_dewfall PUBLIC tessera PRIVATE dew_access)
    # Its headers include its core's, which it does not pass on.
    target_include_directories(tessera_dewfall SYSTEM PRIVATE $<TARGET_PROPERTY:dew_core,INTERFACE_INCLUDE_DIRECTORIES>)
endif()

# What makes heights into tiles. Nothing that shows a map needs it.
set(TESSERA_CONVERT_TARGET)
if(TESSERA_BUILD_TOOLS)
    set(TESSERA_CONVERT_TARGET tessera_convert)
    add_library(tessera_convert STATIC src/convert/zip.cpp src/convert/geotiff.cpp src/convert/coverage.cpp src/convert/terrain_png.cpp src/convert/heights.cpp src/convert/copy.cpp)
    target_link_libraries(tessera_convert PUBLIC tessera PRIVATE vio_objstore libdeflate_static)
    add_executable(tessera_heights tools/heights.cpp)
    target_link_libraries(tessera_heights PRIVATE tessera_convert)
endif()

foreach(target tessera_gpu tessera ${TESSERA_DEWFALL_TARGET} ${TESSERA_CONVERT_TARGET})
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    endif()
endforeach()

if(EMSCRIPTEN)
    # A page: the folder `site` in the build is all of it, for any host of plain files.
    set(site "${CMAKE_CURRENT_BINARY_DIR}/site")
    add_executable(tessera_viewer examples/viewer.cpp examples/viewer_gpu.cpp examples/viewer_page.cpp)
    target_link_libraries(tessera_viewer PRIVATE tessera vui::vui vui::ui)
    set_target_properties(tessera_viewer PROPERTIES OUTPUT_NAME tessera)
    set(fonts "${CMAKE_CURRENT_SOURCE_DIR}/web/fonts")
    # The fonts are where a Linux has them, which is where both libraries look.
    target_link_options(tessera_viewer PRIVATE -sENVIRONMENT=web -sFETCH=1 -sEXPORTED_FUNCTIONS=_main,_malloc -sEXPORTED_RUNTIME_METHODS=ENV -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sSTACK_SIZE=1MB
        "--embed-file=${fonts}@/usr/share/fonts/truetype/dejavu")
    file(GLOB font_files CONFIGURE_DEPENDS "${fonts}/*.ttf")
    set_property(TARGET tessera_viewer APPEND PROPERTY LINK_DEPENDS ${font_files})
    # What cuts up the tiles is a program of its own, so that nothing is shared and the page needs no
    # special headers.
    add_executable(tessera_worker src/tile_worker.cpp)
    target_include_directories(tessera_worker PRIVATE src)
    target_link_libraries(tessera_worker PRIVATE tessera)
    target_link_options(tessera_worker PRIVATE -sENVIRONMENT=worker -sEXPORTED_FUNCTIONS=_main,_malloc,_free -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/web/worker_pre.js")
    set_property(TARGET tessera_worker APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/web/worker_pre.js")
    set_target_properties(tessera_viewer tessera_worker PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${site}")
    add_custom_target(tessera_site ALL
        COMMAND ${CMAKE_COMMAND} "-DSITE=${site}" "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/web" "-DHEIGHTS=${TESSERA_WEB_HEIGHTS}" -P "${CMAKE_CURRENT_SOURCE_DIR}/web/site.cmake"
        VERBATIM)
    add_dependencies(tessera_site tessera_viewer tessera_worker)
else()
    add_executable(tessera_snapshot examples/snapshot.cpp)
    target_link_libraries(tessera_snapshot PRIVATE tessera)
    if(TESSERA_DEWFALL)
        target_link_libraries(tessera_snapshot PRIVATE tessera_dewfall)
        target_compile_definitions(tessera_snapshot PRIVATE TESSERA_DEWFALL)
    endif()
    add_executable(tessera_bench examples/bench.cpp)
    target_link_libraries(tessera_bench PRIVATE tessera)
endif()
if(TESSERA_BUILD_VIEWER AND NOT EMSCRIPTEN)
    add_executable(tessera_viewer examples/viewer.cpp examples/viewer_gpu.cpp)
    target_link_libraries(tessera_viewer PRIVATE tessera vui::vui vui::ui)
    if(TESSERA_DEWFALL)
        target_link_libraries(tessera_viewer PRIVATE tessera_dewfall)
        target_compile_definitions(tessera_viewer PRIVATE TESSERA_DEWFALL)
    endif()
endif()

# Not in a browser, where nothing may be waited for.
if(TESSERA_BUILD_TESTS AND NOT EMSCRIPTEN)
    enable_testing()
    add_executable(tessera_tests test/main.cpp test/test_quadtree.cpp test/test_mvt.cpp test/test_geometry.cpp test/test_labels.cpp test/test_text.cpp test/test_source.cpp test/test_archive.cpp test/test_gpu.cpp test/test_map.cpp test/test_carry.cpp test/test_relief.cpp)
    if(TESSERA_DEWFALL)
        target_sources(tessera_tests PRIVATE test/test_dewfall.cpp)
        target_link_libraries(tessera_tests PRIVATE tessera_dewfall)
    endif()
    if(TESSERA_BUILD_TOOLS)
        target_sources(tessera_tests PRIVATE test/test_convert.cpp)
        target_link_libraries(tessera_tests PRIVATE tessera_convert)
    endif()
    target_include_directories(tessera_tests PRIVATE "${doctest_SOURCE_DIR}")
    target_link_libraries(tessera_tests PRIVATE tessera tessera_freetype)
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
    set(entries fill_vertex fill_fragment line_vertex line_fragment glyph_vertex glyph_fragment
        ground_vertex ground_fragment solid_vertex solid_fragment point_vertex point_fragment)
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
            COMMAND ${TESSERA_SLANGC} ${shader_source} -DTESSERA_CLIP_Z_BOTH -target glsl -entry ${entry} -stage ${stage} -o ${shader_dir}/${entry}.glsl)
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
