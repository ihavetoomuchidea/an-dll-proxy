cmake_minimum_required(VERSION 3.20)
project(d3d12_proxy LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_SPIN_CUBE "Build D3D12 spinning cube sample" OFF)

add_library(proxy_d3d12 SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/d3d12.def
)

# A second copy named D3D12Core.dll for Agility SDK games.
# Same exports/behavior; at runtime it detects its own filename and loads D3D12Core_real.dll.
add_library(proxy_d3d12core SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/d3d12core.def
)

target_include_directories(proxy_d3d12 PRIVATE /src)
target_include_directories(proxy_d3d12core PRIVATE /src)

if (MSVC)
    # Static CRT so the DLL/EXE runs on machines without VC++ runtime installed.
    set_property(TARGET proxy_d3d12 PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set_property(TARGET proxy_d3d12core PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    target_compile_options(proxy_d3d12 PRIVATE /W3 /permissive- /DUNICODE /D_UNICODE)
    target_link_options(proxy_d3d12 PRIVATE /GUARD:CF)
    target_compile_options(proxy_d3d12 PRIVATE /guard:cf)
    set_target_properties(proxy_d3d12 PROPERTIES OUTPUT_NAME "d3d12" PREFIX "")

    target_compile_options(proxy_d3d12core PRIVATE /W3 /permissive- /DUNICODE /D_UNICODE)
    target_compile_options(proxy_d3d12core PRIVATE /guard:cf)
    target_link_options(proxy_d3d12core PRIVATE /GUARD:CF)
    set_target_properties(proxy_d3d12core PROPERTIES OUTPUT_NAME "D3D12Core" PREFIX "")
else()
    target_compile_options(proxy_d3d12 PRIVATE -municode -Wall)
    set_target_properties(proxy_d3d12 PROPERTIES OUTPUT_NAME "d3d12" PREFIX "")

    target_compile_options(proxy_d3d12core PRIVATE -municode -Wall)
    set_target_properties(proxy_d3d12core PROPERTIES OUTPUT_NAME "D3D12Core" PREFIX "")
endif()

target_link_libraries(proxy_d3d12 PRIVATE dxguid)
target_link_libraries(proxy_d3d12core PRIVATE dxguid)

if (BUILD_SPIN_CUBE)
    add_executable(spin_cube WIN32 samples/spin_cube.cpp)
    target_compile_definitions(spin_cube PRIVATE UNICODE _UNICODE)
    if (MSVC)
        set_property(TARGET spin_cube PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(spin_cube PRIVATE /W3 /permissive-)
    endif()
    # Link against system d3d12 import lib (not our proxy target)
    target_link_libraries(spin_cube PRIVATE d3d12 dxgi d3dcompiler user32)
    set_target_properties(spin_cube PROPERTIES OUTPUT_NAME "d3d12_spin_cube")
endif()
