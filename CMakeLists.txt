cmake_minimum_required(VERSION 3.20)

# Vendored DirectX-Headers (d3d12.h) take priority over any SDK version.
include_directories(BEFORE ${CMAKE_CURRENT_SOURCE_DIR}/vendor)
project(d3d12_proxy LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_SPIN_CUBE "Build D3D12 spinning cube sample" OFF)
option(BUILD_ACE_BABYSITTER "Build the ACE service babysitter (kill-after-delay probe)" OFF)
option(BUILD_DX12_PROBE "Build the step-by-step D3D12/D3D11 capability probe" OFF)
option(BUILD_LAUNCHER "Build d3d12 launcher/injector" ON)

if (MSVC)
    enable_language(ASM_MASM)
    set(EXTRA_THUNKS src/extra_thunks.asm)
    set(D3D11_THUNKS src_d3d11/d3d11_thunks.asm)
else()
    set(EXTRA_THUNKS)
    set(D3D11_THUNKS)
endif()

option(BUILD_D3D11_PROXY "Build the d3d11.dll proxy (FL 11_1 / SM 5.1 with UAV repair)" ON)
add_library(proxy_d3d12 SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/proxy_config.cpp
    src/wrapper_d3d12on11.cpp
    src/d3d12.def
    ${EXTRA_THUNKS}
)

# A second copy named D3D12Core.dll for Agility SDK games.
add_library(proxy_d3d12core SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/proxy_config.cpp
    src/wrapper_d3d12on11.cpp
    src/d3d12core.def
    ${EXTRA_THUNKS}
)

target_include_directories(proxy_d3d12 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_include_directories(proxy_d3d12core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

if (MSVC)
    # Static CRT so the DLL/EXE runs on machines without VC++ runtime installed.
    foreach(tgt proxy_d3d12 proxy_d3d12core)
        set_property(TARGET ${tgt} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(${tgt} PRIVATE /W3 /permissive- /DUNICODE /D_UNICODE)
    endforeach()
    set_target_properties(proxy_d3d12 PROPERTIES OUTPUT_NAME "d3d12" PREFIX "")
    set_target_properties(proxy_d3d12core PROPERTIES OUTPUT_NAME "D3D12Core" PREFIX "")
else()
    foreach(tgt proxy_d3d12 proxy_d3d12core)
        target_compile_options(${tgt} PRIVATE -Wall)
    endforeach()
    set_target_properties(proxy_d3d12 PROPERTIES OUTPUT_NAME "d3d12" PREFIX "")
    set_target_properties(proxy_d3d12core PROPERTIES OUTPUT_NAME "D3D12Core" PREFIX "")
endif()

target_link_libraries(proxy_d3d12 PRIVATE dxguid dxgi)
target_link_libraries(proxy_d3d12core PRIVATE dxguid dxgi)

# ---------------------------------------------------------------------------
# d3d11.dll proxy
# ---------------------------------------------------------------------------
# Forwarded exports are ABI-agnostic MASM tail-jumps, so the proxy does not need to
# declare (or even know) the signature of any export it does not wrap.
if (BUILD_D3D11_PROXY)
    add_library(proxy_d3d11 SHARED
        src_d3d11/proxy_d3d11.cpp
        src_d3d11/uav_hook.cpp
        src_d3d11/device_wrapper.cpp
        src_d3d11/call_trace.cpp
        src_d3d11/stealth.cpp
        src_d3d11/crash_recorder.cpp
        src/proxy_config.cpp
        src_d3d11/d3d11.def
        ${D3D11_THUNKS}
    )
    target_include_directories(proxy_d3d11 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(proxy_d3d11 PRIVATE dxguid dxgi)
    if (MSVC)
        set_property(TARGET proxy_d3d11 PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(proxy_d3d11 PRIVATE /W3 /permissive- /DUNICODE /D_UNICODE)
    else()
        target_compile_options(proxy_d3d11 PRIVATE -Wall)
    endif()
    set_target_properties(proxy_d3d11 PROPERTIES OUTPUT_NAME "d3d11" PREFIX "")
endif()

if (BUILD_LAUNCHER)
    add_executable(d3d12_launcher WIN32 src_launcher/launcher.cpp)
    if (MSVC)
        set_property(TARGET d3d12_launcher PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(d3d12_launcher PRIVATE /W3 /permissive- /DUNICODE /D_UNICODE)
    endif()
    target_link_libraries(d3d12_launcher PRIVATE user32 shell32 comdlg32 shlwapi)
    set_target_properties(d3d12_launcher PROPERTIES OUTPUT_NAME "d3d12_launcher")
endif()

if (BUILD_SPIN_CUBE)
    add_executable(spin_cube WIN32 samples/spin_cube.cpp)
    target_compile_definitions(spin_cube PRIVATE UNICODE _UNICODE)
    if (MSVC)
        set_property(TARGET spin_cube PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(spin_cube PRIVATE /W3 /permissive-)
    endif()

if (BUILD_ACE_BABYSITTER)
    add_executable(ace_babysitter tools/ace_babysitter.cpp)
    if (MSVC)
        set_property(TARGET ace_babysitter PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(ace_babysitter PRIVATE /W3 /permissive-)
    endif()
endif()

if (BUILD_DX12_PROBE)
    add_executable(dx12_probe samples/dx12_probe.cpp)
    add_executable(dx11_sampler WIN32 samples/dx11_sampler.cpp)
    add_executable(dx12_stress WIN32 samples/dx12_stress.cpp)
    add_executable(dx12_rotating WIN32 samples/dx12_rotating.cpp)
    if (MSVC)
        set_property(TARGET dx12_probe PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(dx12_probe PRIVATE /W3 /permissive-)
        set_property(TARGET dx11_sampler PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(dx11_sampler PRIVATE /W3 /permissive-)
        target_link_libraries(dx11_sampler PRIVATE d3d11 dxgi d3dcompiler)
        set_property(TARGET dx12_stress PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(dx12_stress PRIVATE /W3 /permissive-)
        target_link_libraries(dx12_stress PRIVATE d3d12 dxgi d3dcompiler)
        set_property(TARGET dx12_rotating PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(dx12_rotating PRIVATE /W3 /permissive-)
        target_link_libraries(dx12_rotating PRIVATE d3d12 dxgi d3dcompiler)
    endif()
endif()
    # Link against system d3d12 import lib (not our proxy target)
    target_link_libraries(spin_cube PRIVATE d3d12 dxgi d3dcompiler user32)
    set_target_properties(spin_cube PROPERTIES OUTPUT_NAME "d3d12_spin_cube")
endif()
