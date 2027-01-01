#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <cstdarg>
#include <mutex>
#include <cstring>

#include "device_hook.h"

#pragma comment(lib, "dxguid.lib")

static std::mutex g_logMutex;
static wchar_t g_logPath[MAX_PATH] = {};
static bool g_logReady = false;
static HMODULE g_selfModule = nullptr;

static void InitLog() {
    if (g_logReady || !g_selfModule) return;
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(g_selfModule, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    for (DWORD i = n; i > 0; --i) {
        if (path[i - 1] == L'\\' || path[i - 1] == L'/') { path[i] = L'\0'; break; }
        if (i == 1) path[0] = L'\0';
    }
    wcsncat_s(g_logPath, path, _TRUNCATE);
    wcsncat_s(g_logPath, L"d3d12_proxy.log", _TRUNCATE);
    g_logReady = true;
}

void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logReady) return;
    FILE* f = nullptr;
    _wfopen_s(&f, g_logPath, L"a");
    if (!f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(f, "[%02u:%02u:%02u.%03u][tid %lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId());
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fprintf(f, "\n");
    fclose(f);
}

static HMODULE g_realD3D12 = nullptr;

typedef HRESULT(WINAPI* PFN_D3D12CreateDevice)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
typedef HRESULT(WINAPI* PFN_D3D12GetDebugInterface)(REFIID, void**);
typedef HRESULT(WINAPI* PFN_D3D12CreateRootSignatureDeserializer)(LPCVOID, SIZE_T, REFIID, void**);
typedef HRESULT(WINAPI* PFN_D3D12SerializeRootSignature)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
typedef HRESULT(WINAPI* PFN_D3D12SerializeVersionedRootSignature)(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC*, ID3DBlob**, ID3DBlob**);
typedef HRESULT(WINAPI* PFN_D3D12GetInterface)(REFCLSID, REFIID, void**);
typedef HRESULT(WINAPI* PFN_D3D12EnableExperimentalFeatures)(UINT, const IID*, void*, UINT*);
typedef HRESULT(WINAPI* PFN_D3D12CreateVersionedRootSignatureDeserializer)(LPCVOID, SIZE_T, REFIID, void**);

static PFN_D3D12CreateDevice g_real_D3D12CreateDevice = nullptr;
static PFN_D3D12GetDebugInterface g_real_D3D12GetDebugInterface = nullptr;
static PFN_D3D12CreateRootSignatureDeserializer g_real_D3D12CreateRootSignatureDeserializer = nullptr;
static PFN_D3D12SerializeRootSignature g_real_D3D12SerializeRootSignature = nullptr;
static PFN_D3D12SerializeVersionedRootSignature g_real_D3D12SerializeVersionedRootSignature = nullptr;
static PFN_D3D12GetInterface g_real_D3D12GetInterface = nullptr;
static PFN_D3D12EnableExperimentalFeatures g_real_D3D12EnableExperimentalFeatures = nullptr;
static PFN_D3D12CreateVersionedRootSignatureDeserializer g_real_D3D12CreateVersionedRootSignatureDeserializer = nullptr;

static void LoadRealD3D12() {
    if (g_realD3D12) return;
    wchar_t sysDir[MAX_PATH] = {};
    UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) { Log("GetSystemDirectoryW failed"); return; }
    wchar_t realPath[MAX_PATH] = {};
    wcsncat_s(realPath, sysDir, _TRUNCATE);
    wcsncat_s(realPath, L"\\d3d12.dll", _TRUNCATE);
    g_realD3D12 = LoadLibraryW(realPath);
    if (!g_realD3D12) { Log("Failed to load real d3d12.dll (%ls) err=%lu", realPath, GetLastError()); return; }
    Log("Loaded real d3d12.dll: %ls", realPath);

    g_real_D3D12CreateDevice = (PFN_D3D12CreateDevice)GetProcAddress(g_realD3D12, "D3D12CreateDevice");
    g_real_D3D12GetDebugInterface = (PFN_D3D12GetDebugInterface)GetProcAddress(g_realD3D12, "D3D12GetDebugInterface");
    g_real_D3D12CreateRootSignatureDeserializer = (PFN_D3D12CreateRootSignatureDeserializer)GetProcAddress(g_realD3D12, "D3D12CreateRootSignatureDeserializer");
    g_real_D3D12SerializeRootSignature = (PFN_D3D12SerializeRootSignature)GetProcAddress(g_realD3D12, "D3D12SerializeRootSignature");
    g_real_D3D12SerializeVersionedRootSignature = (PFN_D3D12SerializeVersionedRootSignature)GetProcAddress(g_realD3D12, "D3D12SerializeVersionedRootSignature");
    g_real_D3D12GetInterface = (PFN_D3D12GetInterface)GetProcAddress(g_realD3D12, "D3D12GetInterface");
    g_real_D3D12EnableExperimentalFeatures = (PFN_D3D12EnableExperimentalFeatures)GetProcAddress(g_realD3D12, "D3D12EnableExperimentalFeatures");
    g_real_D3D12CreateVersionedRootSignatureDeserializer = (PFN_D3D12CreateVersionedRootSignatureDeserializer)GetProcAddress(g_realD3D12, "D3D12CreateVersionedRootSignatureDeserializer");

    Log("Exports: CreateDevice=%p GetDebugInterface=%p GetInterface=%p SerializeRS=%p SerializeVRS=%p RSDeser=%p VRSDeser=%p EnableExp=%p",
        (void*)g_real_D3D12CreateDevice, (void*)g_real_D3D12GetDebugInterface, (void*)g_real_D3D12GetInterface,
        (void*)g_real_D3D12SerializeRootSignature, (void*)g_real_D3D12SerializeVersionedRootSignature,
        (void*)g_real_D3D12CreateRootSignatureDeserializer, (void*)g_real_D3D12CreateVersionedRootSignatureDeserializer,
        (void*)g_real_D3D12EnableExperimentalFeatures);
}

static void EnsureInit() { InitLog(); LoadRealD3D12(); }

const char* FeatureName(D3D12_FEATURE f) {
    switch (f) {
    case D3D12_FEATURE_D3D12_OPTIONS: return "D3D12_OPTIONS";
    case D3D12_FEATURE_ARCHITECTURE: return "ARCHITECTURE";
    case D3D12_FEATURE_FEATURE_LEVELS: return "FEATURE_LEVELS";
    case D3D12_FEATURE_FORMAT_SUPPORT: return "FORMAT_SUPPORT";
    case D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS: return "MULTISAMPLE_QUALITY_LEVELS";
    case D3D12_FEATURE_FORMAT_INFO: return "FORMAT_INFO";
    case D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT: return "GPU_VIRTUAL_ADDRESS_SUPPORT";
    case D3D12_FEATURE_SHADER_MODEL: return "SHADER_MODEL";
    case D3D12_FEATURE_D3D12_OPTIONS1: return "D3D12_OPTIONS1";
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_SUPPORT: return "PROTECTED_RESOURCE_SESSION_SUPPORT";
    case D3D12_FEATURE_ROOT_SIGNATURE: return "ROOT_SIGNATURE";
    case D3D12_FEATURE_ARCHITECTURE1: return "ARCHITECTURE1";
    case D3D12_FEATURE_D3D12_OPTIONS2: return "D3D12_OPTIONS2";
    case D3D12_FEATURE_SHADER_CACHE: return "SHADER_CACHE";
    case D3D12_FEATURE_COMMAND_QUEUE_PRIORITY: return "COMMAND_QUEUE_PRIORITY";
    case D3D12_FEATURE_D3D12_OPTIONS3: return "D3D12_OPTIONS3";
    case D3D12_FEATURE_EXISTING_HEAPS: return "EXISTING_HEAPS";
    case D3D12_FEATURE_D3D12_OPTIONS4: return "D3D12_OPTIONS4";
    case D3D12_FEATURE_SERIALIZATION: return "SERIALIZATION";
    case D3D12_FEATURE_CROSS_NODE: return "CROSS_NODE";
    case D3D12_FEATURE_D3D12_OPTIONS5: return "D3D12_OPTIONS5";
    case D3D12_FEATURE_D3D12_OPTIONS6: return "D3D12_OPTIONS6";
    case D3D12_FEATURE_QUERY_META_COMMAND: return "QUERY_META_COMMAND";
    case D3D12_FEATURE_D3D12_OPTIONS7: return "D3D12_OPTIONS7";
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPE_COUNT: return "PROTECTED_RESOURCE_SESSION_TYPE_COUNT";
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPES: return "PROTECTED_RESOURCE_SESSION_TYPES";
    default: return "UNKNOWN";
    }
}

const char* FLName(D3D_FEATURE_LEVEL fl) {
    switch (fl) {
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    case D3D_FEATURE_LEVEL_12_2: return "12_2";
    default: return "??";
    }
}

static void MaybeHookDevice(REFIID /*riid*/, void** ppDevice) {
    if (!ppDevice || !*ppDevice) return;
    // Always QI for ID3D12Device so we work regardless of which version IID was requested.
    ID3D12Device* dev = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(*ppDevice)->QueryInterface(__uuidof(ID3D12Device), (void**)&dev)) && dev) {
        InstallDeviceHook(dev);
        dev->Release();
    } else {
        // Fallback: treat the returned pointer as a device.
        InstallDeviceHook(reinterpret_cast<ID3D12Device*>(*ppDevice));
    }
}

extern "C" HRESULT WINAPI Proxy_D3D12CreateDevice(
    IUnknown* pAdapter, D3D_FEATURE_LEVEL MinimumFeatureLevel, REFIID riid, void** ppDevice)
{
    EnsureInit();
    Log("D3D12CreateDevice called: requested FL=%s (0x%x), ppDevice=%p", FLName(MinimumFeatureLevel), (unsigned)MinimumFeatureLevel, ppDevice);
    if (!g_real_D3D12CreateDevice) { Log("  real D3D12CreateDevice not available"); return E_NOINTERFACE; }

    HRESULT hr = g_real_D3D12CreateDevice(pAdapter, MinimumFeatureLevel, riid, ppDevice);
    Log("  real D3D12CreateDevice(req=%s) -> 0x%08X", FLName(MinimumFeatureLevel), (unsigned)hr);

    if (FAILED(hr) && MinimumFeatureLevel > D3D_FEATURE_LEVEL_11_1) {
        Log("  retrying with FL=11_1 fallback...");
        HRESULT hr2 = g_real_D3D12CreateDevice(pAdapter, D3D_FEATURE_LEVEL_11_1, riid, ppDevice);
        Log("  real D3D12CreateDevice(req=11_1) -> 0x%08X", (unsigned)hr2);
        if (SUCCEEDED(hr2)) hr = hr2;
    }

    if (SUCCEEDED(hr)) MaybeHookDevice(riid, ppDevice);
    return hr;
}

extern "C" HRESULT WINAPI Proxy_D3D12GetDebugInterface(REFIID riid, void** ppvDebug) {
    EnsureInit(); Log("D3D12GetDebugInterface called");
    if (!g_real_D3D12GetDebugInterface) return E_NOINTERFACE;
    HRESULT hr = g_real_D3D12GetDebugInterface(riid, ppvDebug);
    Log("  -> 0x%08X", (unsigned)hr); return hr;
}

extern "C" HRESULT WINAPI Proxy_D3D12CreateRootSignatureDeserializer(
    LPCVOID pSrcData, SIZE_T SrcDataSizeInBytes, REFIID pRootSignatureDeserializerInterface, void** ppRootSignatureDeserializer) {
    EnsureInit(); if (!g_real_D3D12CreateRootSignatureDeserializer) return E_NOINTERFACE;
    return g_real_D3D12CreateRootSignatureDeserializer(pSrcData, SrcDataSizeInBytes, pRootSignatureDeserializerInterface, ppRootSignatureDeserializer);
}

extern "C" HRESULT WINAPI Proxy_D3D12SerializeRootSignature(
    const D3D12_ROOT_SIGNATURE_DESC* pRootSignature, D3D_ROOT_SIGNATURE_VERSION Version, ID3DBlob** ppBlob, ID3DBlob** ppErrorBlob) {
    EnsureInit(); if (!g_real_D3D12SerializeRootSignature) return E_NOINTERFACE;
    return g_real_D3D12SerializeRootSignature(pRootSignature, Version, ppBlob, ppErrorBlob);
}

extern "C" HRESULT WINAPI Proxy_D3D12SerializeVersionedRootSignature(
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* pRootSignature, ID3DBlob** ppBlob, ID3DBlob** ppErrorBlob) {
    EnsureInit(); if (!g_real_D3D12SerializeVersionedRootSignature) return E_NOINTERFACE;
    return g_real_D3D12SerializeVersionedRootSignature(pRootSignature, ppBlob, ppErrorBlob);
}

extern "C" HRESULT WINAPI Proxy_D3D12GetInterface(REFCLSID rclsid, REFIID riid, void** ppvDebug) {
    EnsureInit(); Log("D3D12GetInterface called");
    if (!g_real_D3D12GetInterface) return E_NOINTERFACE;
    HRESULT hr = g_real_D3D12GetInterface(rclsid, riid, ppvDebug);
    Log("  -> 0x%08X", (unsigned)hr);
    if (SUCCEEDED(hr)) MaybeHookDevice(riid, ppvDebug);
    return hr;
}

extern "C" HRESULT WINAPI Proxy_D3D12EnableExperimentalFeatures(
    UINT NumFeatures, const IID* pIIDs, void* pConfigurationStructs, UINT* pConfigurationStructSizes) {
    EnsureInit(); Log("D3D12EnableExperimentalFeatures called (NumFeatures=%u)", NumFeatures);
    if (!g_real_D3D12EnableExperimentalFeatures) return E_NOINTERFACE;
    HRESULT hr = g_real_D3D12EnableExperimentalFeatures(NumFeatures, pIIDs, pConfigurationStructs, pConfigurationStructSizes);
    Log("  -> 0x%08X", (unsigned)hr); return hr;
}

extern "C" HRESULT WINAPI Proxy_D3D12CreateVersionedRootSignatureDeserializer(
    LPCVOID pSrcData, SIZE_T SrcDataSizeInBytes, REFIID pRootSignatureDeserializerInterface, void** ppRootSignatureDeserializer) {
    EnsureInit();
    if (!g_real_D3D12CreateVersionedRootSignatureDeserializer) return E_NOINTERFACE;
    return g_real_D3D12CreateVersionedRootSignatureDeserializer(pSrcData, SrcDataSizeInBytes, pRootSignatureDeserializerInterface, ppRootSignatureDeserializer);
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_selfModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
        InitLog();
        Log("=== d3d12 proxy loaded (pid=%lu) ===", GetCurrentProcessId());
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        Log("=== d3d12 proxy unloading ===");
    }
    return TRUE;
}
