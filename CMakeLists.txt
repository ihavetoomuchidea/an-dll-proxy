cmake_minimum_required(VERSION 3.20)
project(d3d12_proxy LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(d3d12 SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/d3d12.def
)

target_include_directories(d3d12 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

if (MSVC)
    target_compile_options(d3d12 PRIVATE /W3 /permissive- /guard:cf /DUNICODE /D_UNICODE)
    target_link_options(d3d12 PRIVATE /GUARD:CF)
    # Produce plain d3d12.dll
    set_target_properties(d3d12 PROPERTIES OUTPUT_NAME "d3d12")
    set_target_properties(d3d12 PROPERTIES PREFIX "")
else()
    # MinGW/GCC fallback
    target_compile_options(d3d12 PRIVATE -municode -Wall)
    set_target_properties(d3d12 PROPERTIES OUTPUT_NAME "d3d12")
    set_target_properties(d3d12 PROPERTIES PREFIX "")
endif()

target_link_libraries(d3d12 PRIVATE dxguid)
