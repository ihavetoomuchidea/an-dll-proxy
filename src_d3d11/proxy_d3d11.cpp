// d3d11.dll proxy: forwards every export to the real System32\d3d11.dll, wraps the two
// device-creation entry points, and installs the device interception in uav_hook.cpp.
//
// Goal: let an engine that was written for D3D12/FL12 run its D3D11 path at FL 11_1 / SM 5.1,
// repairing the specific resource-creation mistakes that make UAV creation fail, and giving
// up loudly (not silently) on anything that genuinely cannot be substituted.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_4.h>   // IDXGIFactory4::EnumWarpAdapter
#include <cstdio>
#include <cstdarg>
#include <mutex>

#include "proxy_config.h"
#include "uav_hook.h"
#include "device_wrapper.h"
#include "crash_recorder.h"
#include "stealth.h"
#include "call_trace.h"
#include "d3d11_pfn.inc"

static std::mutex g_logMutex;
static FILE* g_logFile = nullptr;
static bool g_logInit = false;
static bool g_aceQuiet = false;
static wchar_t g_logPathUsed[MAX_PATH] = {};
static HMODULE g_selfModule = nullptr;
static bool g_realLoaded = false;

void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_logMutex);

    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[2048];
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] ",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    if (n < 0) return;

    va_list args;
    va_start(args, fmt);
    vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, args);
    va_end(args);

    OutputDebugStringA(line);
    OutputDebugStringA("\n");
    if (g_logFile) {
        fprintf(g_logFile, "%s\n", line);
        fflush(g_logFile);
    }
}

static void InitLog() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logInit) return;
    g_logInit = true;
    g_aceQuiet = Cfg().aceQuiet != 0;
    if (g_aceQuiet) return; // ace-quiet: no file on disk, Log() goes to OutputDebugStringA only

    wchar_t moduleDir[MAX_PATH] = {};
    if (g_selfModule) {
        DWORD n = GetModuleFileNameW(g_selfModule, moduleDir, MAX_PATH);
        if (n != 0 && n < MAX_PATH) {
            for (DWORD i = n; i > 0; --i) {
                if (moduleDir[i - 1] == L'\\' || moduleDir[i - 1] == L'/') {
                    moduleDir[i] = L'\0';
                    break;
                }
            }
        }
    }

    // The proxy is routinely loaded in several processes at once (the game plus its helper
    // processes), and the engine may also create more than one device. A single shared log
    // opened with "w" gets truncated and interleaved by every new loader, which destroys
    // exactly the evidence needed to diagnose a startup failure. So the file name carries
    // the PID, and the file is opened for append.
    wchar_t name[MAX_PATH] = {};
    swprintf_s(name, L"d3d11_proxy-%lu.log", GetCurrentProcessId());

    // Preferred location: next to the proxy DLL, which is where a user looks first.
    if (moduleDir[0]) {
        wchar_t path[MAX_PATH] = {};
        wcsncpy_s(path, moduleDir, _TRUNCATE);
        wcsncat_s(path, name, _TRUNCATE);
        FILE* f = nullptr;
        if (_wfopen_s(&f, path, L"a") == 0 && f) {
            g_logFile = f;
            wcsncpy_s(g_logPathUsed, path, _TRUNCATE);
            return;
        }
    }

    // The game may live under Program Files, where a non-elevated process has no write
    // access. Silently losing the log there means losing all diagnostics, so fall back to
    // a per-user location that is always writable.
    wchar_t fallback[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", fallback, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wcsncat_s(fallback, L"\\", _TRUNCATE);
        wcsncat_s(fallback, name, _TRUNCATE);
        FILE* f = nullptr;
        if (_wfopen_s(&f, fallback, L"w") == 0 && f) {
            g_logFile = f;
            wcsncpy_s(g_logPathUsed, fallback, _TRUNCATE);
        }
    }
}

// ---------------------------------------------------------------------------
// real d3d11.dll
// ---------------------------------------------------------------------------
struct ExportSlot {
    const char* name;
    PVOID* storage;
};

#define SLOT(n) { #n, &g_pfn##n }

static const ExportSlot kExports[] = {
    SLOT(CreateDirect3D11DeviceFromDXGIDevice),
    SLOT(CreateDirect3D11SurfaceFromDXGISurface),
    SLOT(D3D11CoreCreateDevice),
    SLOT(D3D11CoreCreateLayeredDevice),
    SLOT(D3D11CoreGetLayeredDeviceSize),
    SLOT(D3D11CoreRegisterLayers),
    SLOT(D3D11CreateDeviceForD3D12),
    SLOT(D3D11On12CreateDevice),
    SLOT(D3DKMTCloseAdapter),
    SLOT(D3DKMTCreateAllocation),
    SLOT(D3DKMTCreateContext),
    SLOT(D3DKMTCreateDevice),
    SLOT(D3DKMTCreateSynchronizationObject),
    SLOT(D3DKMTDestroyAllocation),
    SLOT(D3DKMTDestroyContext),
    SLOT(D3DKMTDestroyDevice),
    SLOT(D3DKMTDestroySynchronizationObject),
    SLOT(D3DKMTEscape),
    SLOT(D3DKMTGetContextSchedulingPriority),
    SLOT(D3DKMTGetDeviceState),
    SLOT(D3DKMTGetDisplayModeList),
    SLOT(D3DKMTGetMultisampleMethodList),
    SLOT(D3DKMTGetRuntimeData),
    SLOT(D3DKMTGetSharedPrimaryHandle),
    SLOT(D3DKMTLock),
    SLOT(D3DKMTOpenAdapterFromHdc),
    SLOT(D3DKMTOpenResource),
    SLOT(D3DKMTPresent),
    SLOT(D3DKMTQueryAdapterInfo),
    SLOT(D3DKMTQueryAllocationResidency),
    SLOT(D3DKMTQueryResourceInfo),
    SLOT(D3DKMTRender),
    SLOT(D3DKMTSetAllocationPriority),
    SLOT(D3DKMTSetContextSchedulingPriority),
    SLOT(D3DKMTSetDisplayMode),
    SLOT(D3DKMTSetDisplayPrivateDriverFormat),
    SLOT(D3DKMTSetGammaRamp),
    SLOT(D3DKMTSetVidPnSourceOwner),
    SLOT(D3DKMTUnlock),
    SLOT(D3DKMTWaitForSynchronizationObject),
    SLOT(D3DKMTWaitForVerticalBlankEvent),
    SLOT(D3DPerformance_BeginEvent),
    SLOT(D3DPerformance_EndEvent),
    SLOT(D3DPerformance_GetStatus),
    SLOT(D3DPerformance_SetMarker),
    SLOT(EnableFeatureLevelUpgrade),
    SLOT(OpenAdapter10),
    SLOT(OpenAdapter10_2),
};

// Resolved separately because these two are wrapped, not thunked.
static decltype(&D3D11CreateDevice) g_realD3D11CreateDevice = nullptr;
static decltype(&D3D11CreateDeviceAndSwapChain) g_realD3D11CreateDeviceAndSwapChain = nullptr;

static void LoadRealD3D11() {
    if (g_realLoaded) return;
    g_realLoaded = true;

    wchar_t sysDir[MAX_PATH] = {};
    UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        Log("FATAL: GetSystemDirectoryW failed (%lu)", GetLastError());
        return;
    }
    wchar_t realPath[MAX_PATH] = {};
    wcsncpy_s(realPath, sysDir, _TRUNCATE);
    wcsncat_s(realPath, L"\\d3d11.dll", _TRUNCATE);

    // Full path is mandatory: a bare "d3d11.dll" would resolve to this proxy again.
    HMODULE real = LoadLibraryExW(realPath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!real) {
        Log("FATAL: LoadLibraryExW(%ls) failed: %lu", realPath, GetLastError());
        return;
    }
    Log("real d3d11.dll loaded from %ls (hmodule=%p)", realPath, (void*)real);

    int missing = 0;
    for (const auto& e : kExports) {
        FARPROC p = GetProcAddress(real, e.name);
        *e.storage = reinterpret_cast<PVOID>(p);
        if (!p) {
            ++missing;
            Log("  missing export: %s", e.name);
        }
    }
    g_realD3D11CreateDevice =
        reinterpret_cast<decltype(g_realD3D11CreateDevice)>(GetProcAddress(real, "D3D11CreateDevice"));
    g_realD3D11CreateDeviceAndSwapChain =
        reinterpret_cast<decltype(g_realD3D11CreateDeviceAndSwapChain)>(
            GetProcAddress(real, "D3D11CreateDeviceAndSwapChain"));

    Log("export resolution: %zu slots, %d missing; D3D11CreateDevice=%p D3D11CreateDeviceAndSwapChain=%p",
        sizeof(kExports) / sizeof(kExports[0]), missing,
        (void*)g_realD3D11CreateDevice, (void*)g_realD3D11CreateDeviceAndSwapChain);

    // The proxy loads from the game directory; its presence in the PEB module list is a
    // flag for packed code that walks modules. Unlink and erase the header before any
    // game code runs.
    StealthHide();
}

static void EnsureInit() {
    InitLog();
    OpenCrashLog();
    if (g_logPathUsed[0]) {
        Log("=== d3d11 proxy loaded; log file: %ls ===", g_logPathUsed);
    } else {
        Log("=== d3d11 proxy loaded; WARNING log file could not be created (no writable location) ===");
    }
    LoadRealD3D11();
    (void)Cfg();
}

// ---------------------------------------------------------------------------
// feature-level clamping
// ---------------------------------------------------------------------------
// WARP adapter, resolved once per process.
//
// Engines commonly enumerate adapters through DXGI themselves and then call
// D3D11CreateDevice with D3D_DRIVER_TYPE_UNKNOWN plus an explicit IDXGIAdapter. Switching
// the driver type to D3D_DRIVER_TYPE_WARP does nothing in that case, because the adapter
// argument wins. To really move to the software rasterizer the adapter itself has to be
// replaced with the WARP adapter, keeping the driver type at UNKNOWN.
static IDXGIAdapter* ResolveWarpAdapterOnce() {
    static IDXGIAdapter* s_warp = nullptr;
    static bool s_tried = false;
    if (s_tried) return s_warp;
    s_tried = true;

    IDXGIFactory1* factory1 = nullptr;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory1);
    if (FAILED(hr) || !factory1) {
        Log("WARP: CreateDXGIFactory1 failed hr=0x%08X", (unsigned)hr);
        return nullptr;
    }

    IDXGIFactory4* factory4 = nullptr;
    hr = factory1->QueryInterface(__uuidof(IDXGIFactory4), (void**)&factory4);
    factory1->Release();
    if (FAILED(hr) || !factory4) {
        Log("WARP: IDXGIFactory4 unavailable hr=0x%08X", (unsigned)hr);
        return nullptr;
    }

    IDXGIAdapter* warp = nullptr;
    hr = factory4->EnumWarpAdapter(__uuidof(IDXGIAdapter), (void**)&warp);
    factory4->Release();
    if (FAILED(hr) || !warp) {
        Log("WARP: EnumWarpAdapter failed hr=0x%08X", (unsigned)hr);
        return nullptr;
    }

    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(warp->GetDesc(&desc))) {
        Log("WARP adapter resolved: \"%ls\" VendorId=0x%04X DeviceId=0x%04X",
            desc.Description, desc.VendorId, desc.DeviceId);
    }
    s_warp = warp;
    return s_warp;
}

// Rewrites the adapter/driver-type pair for ForceWARP. Returns true when a change was made.
static bool ApplyForceWarp(IDXGIAdapter*& adapter, D3D_DRIVER_TYPE& driverType) {
    if (!Cfg().forceWarp) return false;

    IDXGIAdapter* warp = ResolveWarpAdapterOnce();
    if (warp) {
        // An explicit adapter must be paired with D3D_DRIVER_TYPE_UNKNOWN, otherwise
        // D3D11 rejects the call or ignores the adapter.
        if (adapter == warp && driverType == D3D_DRIVER_TYPE_UNKNOWN) return false;
        Log("  ForceWARP=1: replacing adapter %p (driverType=%s) with the WARP adapter",
            (void*)adapter, DriverTypeName(driverType));
        adapter = warp;
        driverType = D3D_DRIVER_TYPE_UNKNOWN;
        return true;
    }

    // No WARP adapter available: at least stop asking for hardware.
    if (driverType == D3D_DRIVER_TYPE_HARDWARE) {
        Log("  ForceWARP=1: no WARP adapter; switching driver type HARDWARE -> WARP");
        adapter = nullptr;
        driverType = D3D_DRIVER_TYPE_WARP;
        return true;
    }
    Log("  ForceWARP=1: requested adapter kept (no WARP adapter available)");
    return false;
}

// The engine may pass a list of acceptable levels. Every entry above the configured
// ceiling is lowered to the ceiling, so the device can never be created at a level the
// rest of the proxy will not support. Levels at or below the ceiling are untouched.
static UINT ClampFeatureLevelList(const D3D_FEATURE_LEVEL* in, UINT count, D3D_FEATURE_LEVEL* out) {
    const ProxyConfig& cfg = Cfg();
    if (!in || count == 0 || !out) return 0;

    UINT written = 0;
    for (UINT i = 0; i < count && written < count; ++i) {
        D3D_FEATURE_LEVEL lvl = in[i];
        if (cfg.clampFeatureLevel && lvl > cfg.maxFeatureLevel) {
            Log("  feature level request %s clamped down to %s",
                FLNameD3D11(lvl), FLNameD3D11(cfg.maxFeatureLevel));
            lvl = cfg.maxFeatureLevel;
        }
        bool duplicate = false;
        for (UINT j = 0; j < written; ++j) {
            if (out[j] == lvl) { duplicate = true; break; }
        }
        if (!duplicate) out[written++] = lvl;
    }
    return written;
}

// ---------------------------------------------------------------------------
// wrapped entry points
// ---------------------------------------------------------------------------
extern "C" HRESULT WINAPI Proxy_D3D11CreateDevice(
    IDXGIAdapter* pAdapter,
    D3D_DRIVER_TYPE DriverType,
    HMODULE Software,
    UINT Flags,
    const D3D_FEATURE_LEVEL* pFeatureLevels,
    UINT FeatureLevels,
    UINT SDKVersion,
    ID3D11Device** ppDevice,
    D3D_FEATURE_LEVEL* pFeatureLevel,
    ID3D11DeviceContext** ppImmediateContext)
{
    EnsureInit();
    const ProxyConfig& cfg = Cfg();

    TraceCall("D3D11CreateDevice enter adapter=%p dt=%u flags=0x%X",
              (void*)pAdapter, (unsigned)DriverType, Flags);
    Log("=== D3D11CreateDevice ===");
    LogD3D11CreateArgs(pAdapter, DriverType, Flags, pFeatureLevels, FeatureLevels);

    if (!g_realD3D11CreateDevice) {
        Log("  real D3D11CreateDevice unavailable");
        return E_FAIL;
    }

    // ForceWARP: run on the CPU rasterizer, the only renderer that can satisfy capabilities
    // this GPU lacks. Replaces the adapter too, because an explicit adapter overrides the
    // driver type (engines pass D3D_DRIVER_TYPE_UNKNOWN + their own adapter).
    IDXGIAdapter* useAdapter = pAdapter;
    D3D_DRIVER_TYPE useDriverType = DriverType;
    ApplyForceWarp(useAdapter, useDriverType);

    D3D_FEATURE_LEVEL clamped[16] = {};
    const D3D_FEATURE_LEVEL* requestLevels = pFeatureLevels;
    UINT requestCount = FeatureLevels;
    if (pFeatureLevels && FeatureLevels > 0) {
        requestCount = ClampFeatureLevelList(pFeatureLevels, FeatureLevels, clamped);
        requestLevels = clamped;
        if (requestCount == 0) {
            requestLevels = nullptr;
            requestCount = 0;
        }
    }

    HRESULT hr = g_realD3D11CreateDevice(useAdapter, useDriverType, useAdapter ? nullptr : Software, Flags,
                                        requestLevels, requestCount, SDKVersion,
                                        ppDevice, pFeatureLevel, ppImmediateContext);
    TraceCall("D3D11CreateDevice exit hr=0x%08X", (unsigned)hr);
    Log("  D3D11CreateDevice -> hr=0x%08X", (unsigned)hr);
    if (SUCCEEDED(hr)) {
        Log("  created: device=%p context=%p featureLevel=%s driverType=%s",
            (void*)(ppDevice ? *ppDevice : nullptr),
            (void*)(ppImmediateContext ? *ppImmediateContext : nullptr),
            pFeatureLevel ? FLNameD3D11(*pFeatureLevel) : "<none>",
            DriverTypeName(useDriverType));
        // ACE-safe UAV repair: heap COM wrapper instead of system-DLL vtable patching.
        // Skippable for the pure-forwarder anti-cheat bisect baseline.
        if (ppDevice && *ppDevice && Cfg().d3d11DisableDeviceWrapper == 0) InstallDeviceWrapper(ppDevice);
    } else {
        Log("  creation failed; driver type=%s adapter=%p flags=0x%X",
            DriverTypeName(useDriverType), (void*)useAdapter, Flags);
    }
    return hr;
}

extern "C" HRESULT WINAPI Proxy_D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter* pAdapter,
    D3D_DRIVER_TYPE DriverType,
    HMODULE Software,
    UINT Flags,
    const D3D_FEATURE_LEVEL* pFeatureLevels,
    UINT FeatureLevels,
    UINT SDKVersion,
    const DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    IDXGISwapChain** ppSwapChain,
    ID3D11Device** ppDevice,
    D3D_FEATURE_LEVEL* pFeatureLevel,
    ID3D11DeviceContext** ppImmediateContext)
{
    EnsureInit();
    const ProxyConfig& cfg = Cfg();

    Log("=== D3D11CreateDeviceAndSwapChain ===");
    LogD3D11CreateArgs(pAdapter, DriverType, Flags, pFeatureLevels, FeatureLevels);
    if (pSwapChainDesc) {
        Log("  swapchain: %ux%u fmt=%u refresh=%u/%u usage=0x%X bufCount=%u samples=%u windowed=%d",
            pSwapChainDesc->BufferDesc.Width, pSwapChainDesc->BufferDesc.Height,
            (unsigned)pSwapChainDesc->BufferDesc.Format,
            pSwapChainDesc->BufferDesc.RefreshRate.Numerator,
            pSwapChainDesc->BufferDesc.RefreshRate.Denominator,
            pSwapChainDesc->BufferUsage, pSwapChainDesc->BufferCount,
            pSwapChainDesc->SampleDesc.Count, pSwapChainDesc->Windowed);
    }

    if (!g_realD3D11CreateDeviceAndSwapChain) {
        Log("  real D3D11CreateDeviceAndSwapChain unavailable");
        return E_FAIL;
    }

    IDXGIAdapter* useAdapter = pAdapter;
    D3D_DRIVER_TYPE useDriverType = DriverType;
    ApplyForceWarp(useAdapter, useDriverType);

    D3D_FEATURE_LEVEL clamped[16] = {};
    const D3D_FEATURE_LEVEL* requestLevels = pFeatureLevels;
    UINT requestCount = FeatureLevels;
    if (pFeatureLevels && FeatureLevels > 0) {
        requestCount = ClampFeatureLevelList(pFeatureLevels, FeatureLevels, clamped);
        requestLevels = clamped;
        if (requestCount == 0) {
            requestLevels = nullptr;
            requestCount = 0;
        }
    }

    HRESULT hr = g_realD3D11CreateDeviceAndSwapChain(
        useAdapter, useDriverType, useAdapter ? nullptr : Software, Flags, requestLevels, requestCount, SDKVersion,
        pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
    TraceCall("D3D11CreateDeviceAndSwapChain exit hr=0x%08X sc=%p dev=%p ctx=%p",
              (unsigned)hr,
              (ppSwapChain && *ppSwapChain) ? (void*)*ppSwapChain : nullptr,
              (ppDevice && *ppDevice) ? (void*)*ppDevice : nullptr,
              (ppImmediateContext && *ppImmediateContext) ? (void*)*ppImmediateContext : nullptr);
    Log("  D3D11CreateDeviceAndSwapChain -> hr=0x%08X", (unsigned)hr);
    if (SUCCEEDED(hr)) {
        Log("  created: device=%p context=%p featureLevel=%s driverType=%s",
            (void*)(ppDevice ? *ppDevice : nullptr),
            (void*)(ppImmediateContext ? *ppImmediateContext : nullptr),
            pFeatureLevel ? FLNameD3D11(*pFeatureLevel) : "<none>",
            DriverTypeName(useDriverType));
        if (ppDevice && *ppDevice && Cfg().d3d11DisableDeviceWrapper == 0) InstallDeviceWrapper(ppDevice);
    }
    return hr;
}

// ---------------------------------------------------------------------------
// DllMain
// ---------------------------------------------------------------------------
BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_selfModule = hinstDLL;
        ProxyConfigSetModule(hinstDLL);
        ProxyConfigSetIniName(L"d3d11_proxy.ini");
        // Register first so our recorder runs before the publisher SDK's handler and the
        // engine's handler, and so the crash still gets a callstack. Skipped in ace-quiet
        // mode: a first-in-line VEH is a highly visible anti-cheat surface.
        if (Cfg().aceQuiet == 0) InstallCrashRecorder(hinstDLL);
        DisableThreadLibraryCalls(hinstDLL);
        // No file I/O here: the loader lock is held. Everything initialises lazily.
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (g_logFile) {
            fclose(g_logFile);
            g_logFile = nullptr;
        }
    }
    return TRUE;
}
