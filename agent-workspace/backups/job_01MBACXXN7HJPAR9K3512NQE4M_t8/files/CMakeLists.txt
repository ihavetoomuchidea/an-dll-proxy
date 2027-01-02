cmake_minimum_required(VERSION 3.20)
project(d3d12_proxy LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_SPIN_CUBE "Build D3D12 spinning cube sample" OFF)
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
option(BUILD_D3D12ON11 "Build the D3D12On11 wrapper (needs the Windows SDK d3d12on11 lib)" OFF)

# Locate d3d12on11.lib in the installed Windows SDK (present on GitHub windows-latest runners
# and any VS install with the SDK). If missing, the wrapper is compiled out and the proxy
# keeps its plain D3D12 behaviour.
if (BUILD_D3D12ON11)
    # The lib lives in every installed Windows SDK under Lib/<ver>/um/x64. find_library
    # cannot expand wildcards, so glob the known roots directly; the env-var path is used
    # when set (VS shells, MSVC toolchain env on runners).
    file(TO_CMAKE_PATH "$ENV{WindowsSdkDir}" SDK_DIR_ENV)
    string(REPLACE "\\" "" SDK_VER_ENV "$ENV{WindowsSDKVersion}")
    set(_d3d12on11_globs
        "${SDK_DIR_ENV}Lib/${SDK_VER_ENV}um/x64/d3d12on11.lib"
        "C:/Program Files (x86)/Windows Kits/10/Lib/*/um/x64/d3d12on11.lib")
    file(GLOB D3D12ON11_LIB ${_d3d12on11_globs})
    if (D3D12ON11_LIB)
        list(GET D3D12ON11_LIB 0 D3D12ON11_LIB)
    endif()
    if (NOT D3D12ON11_LIB)
        # Diagnostics: list what the runner actually has so absence is provable.
        file(GLOB _kit_libs "C:/Program Files (x86)/Windows Kits/10/Lib/*/um/x64/d3d12.lib")
        message(STATUS "d3d12on11 candidates: [${_kit_libs}]")
        message(STATUS "d3d12on11.lib not found - building without the D3D12On11 wrapper")
        set(BUILD_D3D12ON11 OFF)
    else()
        get_filename_component(SDK_UM_DIR "${D3D12ON11_LIB}" DIRECTORY)
        get_filename_component(SDK_INC_ROOT "${SDK_UM_DIR}/../../../Include" ABSOLUTE)
        message(STATUS "d3d12on11 lib: ${D3D12ON11_LIB}")
    endif()
endif()

add_library(proxy_d3d12 SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/proxy_config.cpp
    src/d3d12.def
    ${EXTRA_THUNKS}
)

# A second copy named D3D12Core.dll for Agility SDK games.
add_library(proxy_d3d12core SHARED
    src/dllmain.cpp
    src/device_hook.cpp
    src/proxy_config.cpp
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
if (BUILD_D3D12ON11)
    target_compile_definitions(proxy_d3d12 PRIVATE USE_D3D12ON11=1)
    target_include_directories(proxy_d3d12 PRIVATE "${SDK_INC_ROOT}")
    target_link_directories(proxy_d3d12 BEFORE PRIVATE "${SDK_UM_DIR}")
    target_link_libraries(proxy_d3d12 PRIVATE d3d12on11)
endif()

# ---------------------------------------------------------------------------
# d3d11.dll proxy
# ---------------------------------------------------------------------------
# Forwarded exports are ABI-agnostic MASM tail-jumps, so the proxy does not need to
# declare (or even know) the signature of any export it does not wrap.
if (BUILD_D3D11_PROXY)
    add_library(proxy_d3d11 SHARED
        src_d3d11/proxy_d3d11.cpp
        src_d3d11/uav_hook.cpp
        src_d3d11/context_hook.cpp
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
    # Link against system d3d12 import lib (not our proxy target)
    target_link_libraries(spin_cube PRIVATE d3d12 dxgi d3dcompiler user32)
    set_target_properties(spin_cube PROPERTIES OUTPUT_NAME "d3d12_spin_cube")
endif()
