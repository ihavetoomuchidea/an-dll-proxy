#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <cstdarg>
#include <mutex>
#include <cstring>

#include "device_hook.h"
#include "proxy_config.h"
#include "wrapper_d3d12on11.h"

#pragma comment(lib, "dxguid.lib")

// Agility SDK handshake (defined further down; used by LoadRealD3D12 and DllMain).
extern "C" UINT D3D12SDKVersion;
static UINT ReadHostSdkVersion();
static void VerifySdkVersionAgainstRealCore(UINT reported);

static std::mutex g_logMutex;
static wchar_t g_logPath[MAX_PATH] = {};
static bool g_logReady = false;
static HMODULE g_selfModule = nullptr;

static void InitLog() {
    if (g_logReady) return;
    // If module handle not known yet, try to get it.
    if (!g_selfModule) return;

    wchar_t moduleDir[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(g_selfModule, moduleDir, MAX_PATH);
    if (n != 0 && n < MAX_PATH) {
        for (DWORD i = n; i > 0; --i) {
            if (moduleDir[i - 1] == L'\\' || moduleDir[i - 1] == L'/') { moduleDir[i] = L'\0'; break; }
            if (i == 1) moduleDir[0] = L'\0';
        }
    }

    // Preferred: next to the proxy DLL, where a user looks first.
    if (moduleDir[0]) {
        wchar_t path[MAX_PATH] = {};
        wcsncpy_s(path, moduleDir, _TRUNCATE);
        wcsncat_s(path, L"d3d12_proxy.log", _TRUNCATE);
        FILE* probe = nullptr;
        if (_wfopen_s(&probe, path, L"a") == 0 && probe) {
            fclose(probe);
            wcsncpy_s(g_logPath, path, _TRUNCATE);
            g_logReady = true;
            return;
        }
    }

    // Games under Program Files are not writable for a non-elevated process. Losing the log
    // there means losing every diagnostic, so fall back to a per-user location.
    wchar_t fallback[MAX_PATH] = {};
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", fallback, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wcsncat_s(fallback, L"\\", _TRUNCATE);
        wcsncat_s(fallback, L"d3d12_proxy.log", _TRUNCATE);
        FILE* probe = nullptr;
        if (_wfopen_s(&probe, fallback, L"a") == 0 && probe) {
            fclose(probe);
            wcsncpy_s(g_logPath, fallback, _TRUNCATE);
            g_logReady = true;
        }
    }
}

void Log(const char* fmt, ...) {
    if (!g_logReady) InitLog();
    if (!g_logReady) return;
    std::lock_guard<std::mutex> lock(g_logMutex);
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

// Forwarding slots for extra system d3d12.dll exports (see extra_thunks.asm).
extern "C" {
    FARPROC g_pfnD3D12CoreCreateLayeredDevice = nullptr;
    FARPROC g_pfnD3D12CoreGetLayeredDeviceSize = nullptr;
    FARPROC g_pfnD3D12CoreRegisterLayers = nullptr;
    FARPROC g_pfnD3D12DeviceRemovedExtendedData = nullptr;
    FARPROC g_pfnD3D12PIXEventsReplaceBlock = nullptr;
    FARPROC g_pfnD3D12PIXGetThreadInfo = nullptr;
    FARPROC g_pfnD3D12PIXNotifyWakeFromFenceSignal = nullptr;
    FARPROC g_pfnD3D12PIXReportCounter = nullptr;
    FARPROC g_pfnGetBehaviorValue = nullptr;
    FARPROC g_pfnSetAppCompatStringPointer = nullptr;
    void NullStub();
}

#define RESOLVE_THUNK(name) do { \
    FARPROC p = GetProcAddress(g_realD3D12, #name); \
    g_pfn##name = p ? p : reinterpret_cast<FARPROC>(&NullStub); \
} while (0)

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

static bool EndsWithI(const wchar_t* s, const wchar_t* suffix) {
    if (!s || !suffix) return false;
    size_t ls = wcslen(s);
    size_t lt = wcslen(suffix);
    if (lt > ls) return false;
    return _wcsicmp(s + (ls - lt), suffix) == 0;
}

static void GetSelfDir(wchar_t* out, size_t outCount) {
    out[0] = L'\0';
    if (!g_selfModule || outCount == 0) return;
    DWORD n = GetModuleFileNameW(g_selfModule, out, (DWORD)outCount);
    if (n == 0 || n >= outCount) { out[0] = L'\0'; return; }
    for (DWORD i = n; i > 0; --i) {
        if (out[i - 1] == L'\\' || out[i - 1] == L'/') { out[i] = L'\0'; return; }
    }
    out[0] = L'\0';
}

static HMODULE TryLoad(const wchar_t* path) {
    if (!path || !path[0]) return nullptr;
    HMODULE m = LoadLibraryW(path);
    if (m) Log("Loaded real DLL: %ls", path);
    else Log("LoadLibrary failed: %ls (err=%lu)", path, GetLastError());
    return m;
}

static void LoadRealD3D12() {
    if (g_realD3D12) return;

    wchar_t selfPath[MAX_PATH] = {};
    GetModuleFileNameW(g_selfModule, selfPath, MAX_PATH);
    wchar_t selfDir[MAX_PATH] = {};
    GetSelfDir(selfDir, MAX_PATH);

    const bool isCore = EndsWithI(selfPath, L"\\D3D12Core.dll") || EndsWithI(selfPath, L"D3D12Core.dll");
    const bool isD3D12 = EndsWithI(selfPath, L"\\d3d12.dll") || EndsWithI(selfPath, L"d3d12.dll");

    Log("Proxy self path: %ls (isD3D12=%d isCore=%d)", selfPath, (int)isD3D12, (int)isCore);

    if (isCore) {
        // Agility SDK case: user should rename original D3D12Core.dll -> D3D12Core_real.dll
        // and place this proxy as D3D12Core.dll next to it.
        wchar_t cand[MAX_PATH] = {};
        const wchar_t* names[] = { L"D3D12Core_real.dll", L"D3D12Core_original.dll", L"D3D12Core.orig.dll" };
        for (int i = 0; i < 3 && !g_realD3D12; ++i) {
            cand[0] = L'\0';
            wcsncat_s(cand, selfDir, _TRUNCATE);
            wcsncat_s(cand, names[i], _TRUNCATE);
            g_realD3D12 = TryLoad(cand);
        }
        if (!g_realD3D12) {
            Log("ERROR: Could not find real D3D12Core.dll. Rename the original to D3D12Core_real.dll next to the proxy.");
            return;
        }
        VerifySdkVersionAgainstRealCore(D3D12SDKVersion);
    } else {
        // Default d3d12.dll proxy: load system d3d12.dll
        wchar_t sysDir[MAX_PATH] = {};
        UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) { Log("GetSystemDirectoryW failed"); return; }
        wchar_t realPath[MAX_PATH] = {};
        wcsncat_s(realPath, sysDir, _TRUNCATE);
        wcsncat_s(realPath, L"\\d3d12.dll", _TRUNCATE);
        g_realD3D12 = TryLoad(realPath);
        if (!g_realD3D12) return;
    }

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

    RESOLVE_THUNK(D3D12CoreCreateLayeredDevice);
    RESOLVE_THUNK(D3D12CoreGetLayeredDeviceSize);
    RESOLVE_THUNK(D3D12CoreRegisterLayers);
    RESOLVE_THUNK(D3D12DeviceRemovedExtendedData);
    RESOLVE_THUNK(D3D12PIXEventsReplaceBlock);
    RESOLVE_THUNK(D3D12PIXGetThreadInfo);
    RESOLVE_THUNK(D3D12PIXNotifyWakeFromFenceSignal);
    RESOLVE_THUNK(D3D12PIXReportCounter);
    RESOLVE_THUNK(GetBehaviorValue);
    RESOLVE_THUNK(SetAppCompatStringPointer);
}

// WARP (Windows Advanced Rasterization Platform) is the D3D12 software rasterizer.
// It implements FL 12_1 / SM 6.x in software, which is the only way an SM6 engine can
// run on a GPU that tops out at 11_1. Resolved once per process.
static IUnknown* ResolveWarpAdapter() {
    static IUnknown* s_warp = nullptr;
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
    if (FAILED(hr) || !factory4) {
        Log("WARP: IDXGIFactory4 unavailable hr=0x%08X", (unsigned)hr);
        factory1->Release();
        return nullptr;
    }

    IDXGIAdapter* warp = nullptr;
    hr = factory4->EnumWarpAdapter(__uuidof(IDXGIAdapter), (void**)&warp);
    factory4->Release();
    factory1->Release();
    if (FAILED(hr) || !warp) {
        Log("WARP: EnumWarpAdapter failed hr=0x%08X (no software adapter installed?)", (unsigned)hr);
        return nullptr;
    }

    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(warp->GetDesc(&desc))) {
        Log("WARP adapter resolved: \"%ls\" VendorId=0x%04X DeviceId=0x%04X DedicatedVideoMemory=%llu MB",
            desc.Description, desc.VendorId, desc.DeviceId,
            (unsigned long long)(desc.DedicatedVideoMemory / (1024ull * 1024ull)));
    }
    s_warp = warp;
    return s_warp;
}

// Probe what the *real* hardware can do, ignoring our clamps.
// Called once per process, before/independent of any clamp. This is the ground truth:
// if the GPU tops out at 11_1, no proxy can hand a game SM6 / FL 12_0 behaviour.
static void LogHardwareFeatureLevelProbe() {
    static bool done = false;
    if (done) return;
    done = true;
    if (!g_real_D3D12CreateDevice) return;

    static const struct { D3D_FEATURE_LEVEL fl; const char* name; } kLevels[] = {
        { D3D_FEATURE_LEVEL_12_2, "12_2" },
        { D3D_FEATURE_LEVEL_12_1, "12_1" },
        { D3D_FEATURE_LEVEL_12_0, "12_0" },
        { D3D_FEATURE_LEVEL_11_1, "11_1" },
        { D3D_FEATURE_LEVEL_11_0, "11_0" },
    };

    D3D_FEATURE_LEVEL best = (D3D_FEATURE_LEVEL)0;
    const char* bestName = "none";
    for (const auto& e : kLevels) {
        // ppDevice = NULL means "test only": S_OK / S_FALSE when supported, failure otherwise.
        HRESULT hr = g_real_D3D12CreateDevice(nullptr, e.fl, __uuidof(ID3D12Device), nullptr);
        Log("HARDWARE PROBE: D3D12 FL %s -> hr=0x%08X %s", e.name, (unsigned)hr,
            SUCCEEDED(hr) ? "(supported)" : "(not supported)");
        if (SUCCEEDED(hr) && best == (D3D_FEATURE_LEVEL)0) {
            best = e.fl;
            bestName = e.name;
        }
    }
    if (best != (D3D_FEATURE_LEVEL)0) {
        Log("HARDWARE PROBE RESULT: highest D3D12 feature level on this GPU = %s (0x%x)", bestName, (unsigned)best);
        const D3D_FEATURE_LEVEL maxFL = Cfg().maxFeatureLevel;
        if (best < maxFL) {
            Log("HARDWARE PROBE: configured MaxFeatureLevel (%s) is ABOVE hardware (%s); "
                "clamping cannot unlock capabilities the GPU does not have.",
                bestName, bestName);
        }
    } else {
        Log("HARDWARE PROBE RESULT: no D3D12 feature level succeeded; GPU is not D3D12 capable");
    }

    // The software rasterizer is the fallback when the GPU stops at 11_1 but the engine
    // wants SM6. Probe it unconditionally so the log always says whether WARP is an option.
    IUnknown* warp = ResolveWarpAdapter();
    if (warp) {
        D3D_FEATURE_LEVEL warpBest = (D3D_FEATURE_LEVEL)0;
        const char* warpBestName = "none";
        for (const auto& e : kLevels) {
            HRESULT hr = g_real_D3D12CreateDevice(warp, e.fl, __uuidof(ID3D12Device), nullptr);
            Log("WARP PROBE: D3D12 FL %s -> hr=0x%08X %s", e.name, (unsigned)hr,
                SUCCEEDED(hr) ? "(supported)" : "(not supported)");
            if (SUCCEEDED(hr) && warpBest == (D3D_FEATURE_LEVEL)0) {
                warpBest = e.fl;
                warpBestName = e.name;
            }
        }
        Log("WARP PROBE RESULT: highest D3D12 feature level on WARP = %s (0x%x)", warpBestName, (unsigned)warpBest);
        if (best != (D3D_FEATURE_LEVEL)0 && warpBest > best) {
            Log("RECOMMENDATION: hardware tops out at %s but WARP reaches %s. "
                "If the engine refuses to run due to SM6/FL12 requirements, set ForceWARP=1 in d3d12_proxy.ini.",
                bestName, warpBestName);
        }
    } else {
        Log("WARP PROBE RESULT: WARP adapter unavailable");
    }
}

static void EnsureInit() {
    InitLog();
    LoadRealD3D12();
    // Touching Cfg() here loads (or creates) d3d12_proxy.ini next to the proxy DLL
    // and logs the effective settings on the first call into the proxy.
    (void)Cfg();
    LogHardwareFeatureLevelProbe();
}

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
    default:
        // Best-effort names for newer SDK features (numeric)
        switch ((UINT)f) {
        case 36: return "D3D12_OPTIONS8";
        case 37: return "D3D12_OPTIONS9";
        case 38: return "D3D12_OPTIONS10";
        case 39: return "D3D12_OPTIONS11";
        case 40: return "D3D12_OPTIONS12";
        case 41: return "D3D12_OPTIONS13";
        case 43: return "D3D12_OPTIONS14";
        case 45: return "D3D12_OPTIONS15";
        case 47: return "D3D12_OPTIONS16";
        case 48: return "D3D12_OPTIONS17";
        case 51: return "D3D12_OPTIONS18";
        case 52: return "D3D12_OPTIONS19";
        case 54: return "D3D12_OPTIONS20";
        case 56: return "D3D12_OPTIONS21";
        default: return "UNKNOWN";
        }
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

// ---------------------------------------------------------------------------
// Adapter wrapper: tames DXGI_MEMORY_SEGMENT_GROUP_LOCAL budget queries.
// ---------------------------------------------------------------------------
// UE's WindowsD3D12Device calls IDxgiAdapter3::SetVideoMemoryReservation with
// FMath::Min(AvailableForReservation, GTotalGraphicsMemory). On WARP the swapchain
// memory is process memory, not VRAM, so the driver rejects the reservation with
// E_INVALIDARG (observed in the fatal error). The wrapper clamps every reservation
// request to the driver-reported budget so the call always succeeds, and reports the
// full budget so the engine's total-graphics-memory estimate stays sane.
#include <dxgi1_4.h>

class WarpAdapterWrapper : public IDXGIAdapter3 {
public:
    explicit WarpAdapterWrapper(IDXGIAdapter3* real) : m_real(real) { if (m_real) m_real->AddRef(); }
    ~WarpAdapterWrapper() { if (m_real) m_real->Release(); }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) ||
            riid == __uuidof(IDXGIAdapter) || riid == __uuidof(IDXGIAdapter1) ||
            riid == __uuidof(IDXGIAdapter2) || riid == __uuidof(IDXGIAdapter3)) {
            *out = static_cast<IDXGIAdapter3*>(this);
            AddRef();
            return S_OK;
        }
        // The engine may QI for DXGI-specific device/factory child interfaces; forward.
        return m_real->QueryInterface(riid, out);
    }

    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
        return m_real->GetPrivateData(name, size, data);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
        return m_real->SetPrivateData(name, size, data);
    }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** out) override {
        return m_real->GetParent(riid, out);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* data) override {
        return m_real->SetPrivateDataInterface(name, data);
    }
    HRESULT STDMETHODCALLTYPE EnumOutputs(UINT index, IDXGIOutput** out) override {
        return m_real->EnumOutputs(index, out);
    }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC* desc) override {
        return m_real->GetDesc(desc);
    }
    HRESULT STDMETHODCALLTYPE CheckInterfaceSupport(REFGUID name, LARGE_INTEGER* version) override {
        return m_real->CheckInterfaceSupport(name, version);
    }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_ADAPTER_DESC1* desc) override {
        return m_real->GetDesc1(desc);
    }
    HRESULT STDMETHODCALLTYPE GetDesc2(DXGI_ADAPTER_DESC2* desc) override {
        return m_real->GetDesc2(desc);
    }

    HRESULT STDMETHODCALLTYPE QueryVideoMemoryInfo(UINT node, DXGI_MEMORY_SEGMENT_GROUP segment,
        DXGI_QUERY_VIDEO_MEMORY_INFO* info) override {
        const HRESULT hr = m_real->QueryVideoMemoryInfo(node, segment, info);
        if (SUCCEEDED(hr) && info && info->Budget > 0) {
            // Keep the reported budget, but ensure there is always something reservable.
            if (info->AvailableForReservation > info->Budget / 2)
                info->AvailableForReservation = info->Budget / 2;
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE SetVideoMemoryReservation(UINT node, DXGI_MEMORY_SEGMENT_GROUP segment,
        UINT64 reservation) override {
        // Clamp to at most half of the current budget: WARP reserves whole-system memory,
        // and full reservation is what makes the driver return E_INVALIDARG.
        DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
        if (SUCCEEDED(m_real->QueryVideoMemoryInfo(node, segment, &info)) && info.Budget > 0) {
            const UINT64 capped = info.Budget / 2;
            if (reservation > capped) {
                Log("  adapter: clamping SetVideoMemoryReservation %llu -> %llu (WARP cap)",
                    (unsigned long long)reservation, (unsigned long long)capped);
                reservation = capped;
            }
        }
        return m_real->SetVideoMemoryReservation(node, segment, reservation);
    }
    HRESULT STDMETHODCALLTYPE RegisterHardwareContentProtectionTeardownStatusEvent(HANDLE, DWORD*) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE UnregisterHardwareContentProtectionTeardownStatus(DWORD) override {}
    HRESULT STDMETHODCALLTYPE RegisterVideoMemoryBudgetChangeNotificationEvent(HANDLE, DWORD*) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE UnregisterVideoMemoryBudgetChangeNotification(DWORD) override {}

private:
    IDXGIAdapter3* m_real = nullptr;
    std::atomic<ULONG> m_refs{1};
};

// ---------------------------------------------------------------------------
// WARP adapter vtable patch: the engine holds its own adapter reference obtained from
// dxgi.dll (not the one we pass to D3D12CreateDevice), so wrapping the argument is not
// enough. Patching the real adapter's vtable intercepts every reference. WARP rejects
// SetVideoMemoryReservation with E_INVALIDARG (its memory is process memory, not VRAM);
// the reservation is advisory, so the hook reports success on rejection.
// ---------------------------------------------------------------------------
static void* g_origVMI = nullptr;   // QueryVideoMemoryInfo   (slot 14)
static void* g_origVMR = nullptr;   // SetVideoMemoryReservation (slot 15)
static void** g_patchedAdapterVt = nullptr;

static HRESULT STDMETHODCALLTYPE Hook_AdapterQueryVideoMemoryInfo(
    void* self, UINT node, DXGI_MEMORY_SEGMENT_GROUP segment, DXGI_QUERY_VIDEO_MEMORY_INFO* info)
{
    return reinterpret_cast<HRESULT (STDMETHODCALLTYPE*)(void*, UINT,
        DXGI_MEMORY_SEGMENT_GROUP, DXGI_QUERY_VIDEO_MEMORY_INFO*)>(g_origVMI)(self, node, segment, info);
}

static HRESULT STDMETHODCALLTYPE Hook_AdapterSetVideoMemoryReservation(
    void* self, UINT node, DXGI_MEMORY_SEGMENT_GROUP segment, UINT64 reservation)
{
    HRESULT hr = reinterpret_cast<HRESULT (STDMETHODCALLTYPE*)(void*, UINT,
        DXGI_MEMORY_SEGMENT_GROUP, UINT64)>(g_origVMR)(self, node, segment, reservation);
    if (FAILED(hr)) {
        Log("  adapter: SetVideoMemoryReservation(node=%u, %llu) rejected hr=0x%08X -> reporting S_OK",
            node, (unsigned long long)reservation, (unsigned)hr);
        hr = S_OK;  // advisory call; the engine cannot proceed without success
    }
    return hr;
}

static void PatchWarpAdapterVtable(IDXGIAdapter3* adapter) {
    if (!adapter || g_patchedAdapterVt) return;
    void** vtable = *reinterpret_cast<void***>(adapter);
    if (!vtable) return;
    g_origVMI = vtable[14];
    g_origVMR = vtable[15];
    DWORD oldProtect = 0;
    if (!VirtualProtect(&vtable[14], sizeof(void*) * 2, PAGE_READWRITE, &oldProtect)) return;
    __try {
        vtable[14] = (void*)&Hook_AdapterQueryVideoMemoryInfo;
        vtable[15] = (void*)&Hook_AdapterSetVideoMemoryReservation;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_origVMI = nullptr;
        g_origVMR = nullptr;
    }
    DWORD ignored = 0;
    VirtualProtect(&vtable[14], sizeof(void*) * 2, oldProtect, &ignored);
    FlushInstructionCache(GetCurrentProcess(), &vtable[14], sizeof(void*) * 2);
    if (g_origVMR) g_patchedAdapterVt = vtable;
    Log("  adapter: vtable slots 14/15 patched (QueryVideoMemoryInfo/SetVideoMemoryReservation)");
}

extern "C" HRESULT WINAPI Proxy_D3D12CreateDevice(
    IUnknown* pAdapter, D3D_FEATURE_LEVEL MinimumFeatureLevel, REFIID riid, void** ppDevice)
{
    EnsureInit();
    const ProxyConfig& cfg = Cfg();
    const D3D_FEATURE_LEVEL requestedFL = MinimumFeatureLevel;
    Log("D3D12CreateDevice called: requested FL=%s (0x%x), ppDevice=%p",
        FLName(requestedFL), (unsigned)requestedFL, ppDevice);
    if (!g_real_D3D12CreateDevice) { Log("  real D3D12CreateDevice not available"); return E_NOINTERFACE; }

    if (cfg.useD3D12On11) {
        HRESULT hrW = CreateWrapperDeviceStack(D3D_DRIVER_TYPE_HARDWARE, requestedFL, riid, ppDevice);
        if (SUCCEEDED(hrW)) {
            return hrW;
        }
        Log("  d3d12on11 path failed (hr=0x%08X); falling back to real D3D12", (unsigned)hrW);
    }

    D3D_FEATURE_LEVEL tryFL = requestedFL;
    if (cfg.forceDeviceCreateLevel && requestedFL > cfg.deviceCreateLevel) {
        tryFL = cfg.deviceCreateLevel;
        Log("  ForceDeviceCreateLevel=1: creating device at %s instead of requested %s",
            FLName(tryFL), FLName(requestedFL));
    }

    // WARP path: replace whatever adapter the engine picked with the software rasterizer.
    // This is the only way to satisfy an SM6/FL12 requirement on FL 11_1 hardware.
    if (cfg.forceWarp) {
        IUnknown* warp = ResolveWarpAdapter();
        if (warp) {
            Log("  ForceWARP=1: ignoring engine-selected adapter (%p), creating device on WARP", (void*)pAdapter);
            // Wrap the WARP adapter so SetVideoMemoryReservation clamps to the budget
            // (UE calls it with the full AvailableForReservation; WARP rejects that with
            // E_INVALIDARG, the fatal we are fixing).
            IDXGIAdapter3* warp3 = nullptr;
            if (SUCCEEDED(warp->QueryInterface(__uuidof(IDXGIAdapter3), (void**)&warp3)) && warp3) {
                PatchWarpAdapterVtable(warp3);
                static WarpAdapterWrapper s_warpWrap(warp3);
                warp3->Release();
                warp = &s_warpWrap;
                Log("  adapter wrapped for memory-reservation clamping");
            }
            static const D3D_FEATURE_LEVEL kWarpAttempts[] = {
                D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0,
                D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
            };
            D3D_FEATURE_LEVEL warpFL = requestedFL;
            if (warpFL < D3D_FEATURE_LEVEL_11_0) warpFL = D3D_FEATURE_LEVEL_11_0;

            HRESULT hrW = g_real_D3D12CreateDevice(warp, warpFL, riid, ppDevice);
            Log("  WARP D3D12CreateDevice(req=%s) -> 0x%08X", FLName(warpFL), (unsigned)hrW);
            if (FAILED(hrW)) {
                for (D3D_FEATURE_LEVEL lvl : kWarpAttempts) {
                    if (lvl >= warpFL) continue;  // already tried higher/equal
                    hrW = g_real_D3D12CreateDevice(warp, lvl, riid, ppDevice);
                    Log("  WARP retry(req=%s) -> 0x%08X", FLName(lvl), (unsigned)hrW);
                    if (SUCCEEDED(hrW)) break;
                }
            }
            if (SUCCEEDED(hrW)) {
                Log("  WARP device created. NOTE: software rasterization - expect very low frame rate.");
                MaybeHookDevice(riid, ppDevice);
                return hrW;
            }
            Log("  WARP creation failed for every feature level; falling back to the engine-selected adapter");
        }
    }

    HRESULT hr = g_real_D3D12CreateDevice(pAdapter, tryFL, riid, ppDevice);
    Log("  real D3D12CreateDevice(req=%s) -> 0x%08X", FLName(tryFL), (unsigned)hr);

    bool downgraded = false;
    if (FAILED(hr) && tryFL > D3D_FEATURE_LEVEL_11_1) {
        Log("  retrying with FL=11_1 fallback...");
        HRESULT hr2 = g_real_D3D12CreateDevice(pAdapter, D3D_FEATURE_LEVEL_11_1, riid, ppDevice);
        Log("  real D3D12CreateDevice(req=11_1) -> 0x%08X", (unsigned)hr2);
        if (SUCCEEDED(hr2)) { hr = hr2; downgraded = true; }
    }

    if (downgraded) {
        // The engine asked for a level this GPU cannot provide. It now holds a
        // lower-level device; every capability query will be clamped to match.
        Log("  DEVICE DOWNGRADED: requested %s, actual 11_1. Engine-side features that "
            "require the requested level (~SM6, mesh shaders, enhanced barriers) are NOT available.",
            FLName(requestedFL));
        if (!cfg.downgradeReportSuccess) {
            Log("  DowngradeReportSuccess=0 -> returning E_INVALIDARG instead of S_OK");
            if (ppDevice && *ppDevice) {
                reinterpret_cast<IUnknown*>(*ppDevice)->Release();
                *ppDevice = nullptr;
            }
            return E_INVALIDARG;
        }
    }

    if (SUCCEEDED(hr)) MaybeHookDevice(riid, ppDevice);
    return hr;
}

extern "C" HRESULT WINAPI Proxy_D3D12GetDebugInterface(REFIID riid, void** ppvDebug) {
    EnsureInit();
    const ProxyConfig& cfg = Cfg();
    Log("D3D12GetDebugInterface called (riid=%08lX-%04hX-...)",
        (unsigned long)riid.Data1, riid.Data2);

    // DisableDebugLayer: refuse cleanly with the HRESULT the runtime itself returns when the
    // debug layer component is not installed. Callers already handle this, whereas loading
    // D3D12SDKLayers.dll would validate every D3D12 call and reject release-valid usage.
    if (cfg.disableDebugLayer) {
        Log("  DisableDebugLayer=1 -> returning DXGI_ERROR_SDK_COMPONENT_MISSING (debug layer stays off)");
        if (ppvDebug) *ppvDebug = nullptr;
        return static_cast<HRESULT>(0x887A002D);  // DXGI_ERROR_SDK_COMPONENT_MISSING
    }

    if (!g_real_D3D12GetDebugInterface) return E_NOINTERFACE;
    HRESULT hr = g_real_D3D12GetDebugInterface(riid, ppvDebug);
    Log("  -> 0x%08X", (unsigned)hr);
    if (SUCCEEDED(hr)) {
        Log("  NOTE: debug layer granted. The Agility SDK debug layer (D3D12SDKLayers.dll) is now active:"
            " expect heavy CPU cost and stricter validation. Set DisableDebugLayer=1 to keep it off.");
    }
    return hr;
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

// Agility SDK handshake.
//
// D3D12Core.dll must export D3D12SDKVersion as a *data* UINT, not a function. The D3D12
// loader reads the 32-bit value stored at that export and compares it with the value the
// host executable exports under the same name. A mismatch makes the loader reject this core
// and silently fall back to the in-box one - which is how a game ends up on a different RHI
// without any error the engine can report.
//
// Default matches the Agility SDK 1.611 the engine is built against; DllMain overwrites it
// with whatever the host executable actually asks for.
extern "C" UINT D3D12SDKVersion = 611;

// Reads the D3D12SDKVersion value declared by the host executable, if any.
// Safe to call under the loader lock: it only touches already-loaded modules.
static UINT ReadHostSdkVersion() {
    HMODULE host = GetModuleHandleW(nullptr);
    if (!host) return 0;
    FARPROC p = GetProcAddress(host, "D3D12SDKVersion");
    if (!p) return 0;
    // Exported as data: GetProcAddress returns the address of the variable itself.
    return *reinterpret_cast<const UINT*>(p);
}

// Confirms the loaded core agrees with the host, and reports the case where it does not.
static void VerifySdkVersionAgainstRealCore(UINT reported) {
    if (!g_realD3D12) return;
    FARPROC p = GetProcAddress(g_realD3D12, "D3D12SDKVersion");
    if (!p) {
        Log("SDKVERSION: loaded core has no D3D12SDKVersion export");
        return;
    }
    const UINT coreVersion = *reinterpret_cast<const UINT*>(p);
    Log("SDKVERSION: reporting %u to the loader, loaded core is %u, host requested %u",
        reported, coreVersion, ReadHostSdkVersion());
    if (coreVersion != reported) {
        Log("SDKVERSION: core version (%u) differs from the version reported to the loader (%u). "
            "The loader accepted the core, but the engine expects the %u core's behaviour. "
            "Restore the game's original D3D12Core.dll as D3D12Core_real.dll to avoid a mismatch.",
            coreVersion, reported, reported);
    }
}

// Marker export so the launcher can verify it picked up our proxy DLL.
extern "C" UINT WINAPI Proxy_D3D12ProxyVersion() {
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_selfModule = hinstDLL;
        ProxyConfigSetModule(hinstDLL);
        DisableThreadLibraryCalls(hinstDLL);

        // The Agility SDK version handshake happens immediately after this DLL is loaded,
        // before any exported function is called. It must therefore be resolved here.
        // Reading the host module's export needs no file I/O and no LoadLibrary, so it is
        // safe under the loader lock.
        {
            const UINT host = ReadHostSdkVersion();
            if (host != 0) {
                D3D12SDKVersion = host;
            }
        }

        // Do NOT do file I/O here (loader lock). Logging will init lazily on first call.
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        // Best-effort; avoid heavy work during detach.
    }
    return TRUE;
}
