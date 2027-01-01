cmake_minimum_required(VERSION 3.20)
project(d3d12_proxy LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(d3d12 SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/d3d12.def
)

# A second copy named D3D12Core.dll for Agility SDK games.
# Same exports/behavior; at runtime it detects its own filename and loads D3D12Core_real.dll.
add_library(d3d12core SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/d3d12core.def
)

target_include_directories(d3d12 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_include_directories(d3d12core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

if (MSVC)
    target_compile_options(d3d12 PRIVATE /W3 /permissive- /guard:cf /DUNICODE /D_UNICODE)
    target_link_options(d3d12 PRIVATE /GUARD:CF)
    set_target_properties(d3d12 PROPERTIES OUTPUT_NAME "d3d12")
    set_target_properties(d3d12 PROPERTIES PREFIX "")

    target_compile_options(d3d12core PRIVATE /W3 /permissive- /guard:cf /DUNICODE /D_UNICODE)
    target_link_options(d3d12core PRIVATE /GUARD:CF)
    set_target_properties(d3d12core PROPERTIES OUTPUT_NAME "D3D12Core")
    set_target_properties(d3d12core PROPERTIES PREFIX "")
else()
    target_compile_options(d3d12 PRIVATE -municode -Wall)
    set_target_properties(d3d12 PROPERTIES OUTPUT_NAME "d3d12")
    set_target_properties(d3d12 PROPERTIES PREFIX "")

    target_compile_options(d3d12core PRIVATE -municode -Wall)
    set_target_properties(d3d12core PROPERTIES OUTPUT_NAME "D3D12Core")
    set_target_properties(d3d12core PROPERTIES PREFIX "")
endif()

target_link_libraries(d3d12 PRIVATE dxguid)
target_link_libraries(d3d12core PRIVATE dxguid)
