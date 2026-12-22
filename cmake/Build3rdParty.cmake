macro(Build3rdParty)
    CmDepAddPackage(vio CONFIG PUBLIC_INCLUDE src
        OPTIONS VIO_BUILD_TESTS=OFF VIO_BUILD_EXAMPLES=OFF VIO_BUILD_SHARED=OFF VIO_INSTALL=OFF)

    # vui comes before the text libraries: it builds the same FreeType and HarfBuzz, and one program
    # wants one of each.
    if(TESSERA_BUILD_VIEWER)
        CmDepAddPackage(vui OPTIONS VUI_BUILD_TESTS=OFF VUI_BUILD_EXAMPLES=OFF VUI_FETCH_SLANG=OFF)
    endif()

    add_library(tessera_freetype INTERFACE)
    add_library(tessera_harfbuzz INTERFACE)
    if(TARGET vui::freetype AND TARGET vui::harfbuzz)
        target_link_libraries(tessera_freetype INTERFACE vui::freetype)
        target_link_libraries(tessera_harfbuzz INTERFACE vui::harfbuzz)
    else()
        CmDepAddPackage(freetype OPTIONS
            FT_DISABLE_HARFBUZZ=ON FT_DISABLE_ZLIB=ON FT_DISABLE_BZIP2=ON FT_DISABLE_PNG=ON FT_DISABLE_BROTLI=ON)
        target_link_libraries(tessera_freetype INTERFACE freetype)
        # The amalgamation: one translation unit, with no FreeType in it.
        add_library(tessera_harfbuzz_impl STATIC "${harfbuzz_SOURCE_DIR}/src/harfbuzz.cc")
        target_include_directories(tessera_harfbuzz_impl SYSTEM PUBLIC "${harfbuzz_SOURCE_DIR}/src")
        target_compile_options(tessera_harfbuzz_impl PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/bigobj;/w,-w>)
        target_link_libraries(tessera_harfbuzz INTERFACE tessera_harfbuzz_impl)
    endif()
endmacro()
