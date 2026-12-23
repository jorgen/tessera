cmake_minimum_required(VERSION 3.30)

project(tessera_server VERSION 0.1.0 DESCRIPTION "Static-file server for tessera.limilind.com" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if (MSVC)
    string(REGEX REPLACE "/GR" "/GR-" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    string(REGEX REPLACE "/EHsc" "/EHs-c-" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -D_HAS_EXCEPTIONS=0")
else ()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-rtti -fno-exceptions")
endif ()

# As the other sites on limilind.com: prism serves the built site plus /api/health for the deploy check.
# vio / structify / prism are pinned in cmdep-packages.cmake and resolved in cmdep.lock.
include(FetchContent)
FetchContent_Declare(cmake-dep
        GIT_REPOSITORY https://github.com/jorgen/cmake-dep.git
        GIT_TAG bebc0c5c7084ef973c4540beff8e00a967cb2a6d)
FetchContent_MakeAvailable(cmake-dep)
list(APPEND CMAKE_MODULE_PATH "${cmake-dep_SOURCE_DIR}/cmake")
include(CmDepMain)
CmDepFetch()

# The dependencies build with exceptions and RTTI where their own code needs them.
set(_TESSERA_SAVED_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
string(REPLACE "-fno-exceptions" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
string(REPLACE "-fno-rtti" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
string(REPLACE "/EHs-c-" "/EHsc" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
string(REPLACE "/GR-" "/GR" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
string(REPLACE "-D_HAS_EXCEPTIONS=0" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
CmDepAddPackage(vio CONFIG PUBLIC_INCLUDE src
        OPTIONS VIO_BUILD_TESTS=OFF VIO_BUILD_EXAMPLES=OFF VIO_BUILD_GUI=OFF VIO_BUILD_SHARED=OFF VIO_INSTALL=OFF)
CmDepAddPackage(structify CONFIG
        OPTIONS STRUCTIFY_OPT_BUILD_TESTS=OFF STRUCTIFY_OPT_BUILD_EXAMPLES=OFF STRUCTIFY_OPT_BUILD_BENCHMARKS=OFF STRUCTIFY_OPT_INSTALL=OFF)
CmDepAddPackage(prism CONFIG OPTIONS PRISM_BUILD_TESTS=OFF PRISM_BUILD_EXAMPLES=OFF)
set(CMAKE_CXX_FLAGS "${_TESSERA_SAVED_CXX_FLAGS}")

foreach (dep_target vio structify prism)
    set_property(TARGET ${dep_target} PROPERTY
            INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
            $<TARGET_PROPERTY:${dep_target},INTERFACE_INCLUDE_DIRECTORIES>)
endforeach ()

add_executable(tessera_server main.cpp)
target_link_libraries(tessera_server PRIVATE prism::prism)
