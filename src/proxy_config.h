#pragma once
#include <windows.h>
#include <d3d12.h>
#include <d3dcommon.h>

// Runtime configuration loaded from d3d12_proxy.ini (next to the proxy DLL).
// Goals:
//   1. Let the user bisect which clamp breaks a specific game WITHOUT rebuilding.
//   2. Make every decision the proxy takes observable in d3d12_proxy.log.
struct ProxyConfig {
    // 0 = errors only, 1 = normal (default), 2 = verbose (every query + raw struct dumps)
    int logLevel = 1;

    // ---- capability clamps (CheckFeatureSupport) ----
    bool clampFeatureLevel = true;
    bool clampShaderModel = true;
    bool clampOptions = true;

    D3D_FEATURE_LEVEL maxFeatureLevel = D3D_FEATURE_LEVEL_11_1;
    D3D_SHADER_MODEL maxShaderModel = D3D_SHADER_MODEL_5_1;

    // ---- unsupported feature policy ----
    // zeroUnknownFeatures: feature the real driver rejects gets a zeroed struct + S_OK
    //                      (keeps old behaviour: game sees "capability = none").
    // failUnknownFeatures: same case returns the real failure HRESULT instead.
    // Exactly one of these should be true; if both false the real hr passes through.
    bool zeroUnknownFeatures = true;
    bool failUnknownFeatures = false;

    // ---- device creation ----
    // forceDeviceCreateLevel: ignore what the game asked for and create at deviceCreateLevel.
    // downgradeReportSuccess: when the real device could only be created at a lower level,
    //                         still return S_OK (old behaviour) instead of E_INVALIDARG.
    bool forceDeviceCreateLevel = false;
    D3D_FEATURE_LEVEL deviceCreateLevel = D3D_FEATURE_LEVEL_11_1;
    bool downgradeReportSuccess = true;

    // ---- software rasterizer (WARP) ----
    // forceWarp: create the device on the Windows Advanced Rasterization Platform.
    // WARP is a CPU renderer that implements D3D12 FL 12_1 / SM 6.x, so an engine that
    // requires SM6 can start on hardware that only has FL 11_1. Frame rate will be low.
    // When enabled, capability clamps are skipped (WARP genuinely supports the higher levels).
    bool forceWarp = false;

    // ---- debug layer ----
    // disableDebugLayer: make D3D12GetDebugInterface always report that the SDK component is
    // missing. The Agility SDK debug layer (D3D12SDKLayers.dll) validates every call, which
    // on weak hardware costs more than it renders, and it rejects things the release path
    // accepts. Returning the same HRESULT the runtime uses when the layer is not installed
    // is the cleanest way to keep it off: callers already handle that failure.
    bool disableDebugLayer = false;

    // ---- D3D12On11 wrapper ----
    // Create the D3D12 device on top of a D3D11 device instead of the hardware driver.
    // Only FL 11_1 and below; SM6 shaders cannot compile through this path and any engine
    // feature needing them fails at pipeline creation. Accepted trade-off: the game opens
    // and renders what survives, the rest is dropped.
    bool useD3D12On11 = false;

    // Extra device hooks (fail-log wrappers on unused slots, GetImmediateContext, and
    // the immediate-context trace). They were the regression source: the engine wraps
    // the device in its own heap-vtable object, and patching extra slots of the real
    // vtable desynchronized the wrapper's calls, crashing inside real d3d11.dll on
    // CheckFeatureSupport. Off by default; the UAV/masquerade repairs stay.
    bool d3d11ExtraHooks = false;

    // ---- extra diagnostics ----
    bool logFormatSupport = false;  // log every FORMAT_SUPPORT probe (noisy, useful for UAV issues)
    bool logAllQueries = false;     // log queries that are handled by passthrough

    // Path the config was loaded from (empty if defaults are in use).
    wchar_t sourcePath[MAX_PATH] = {};
    bool loadedFromFile = false;

    // ---------------------------------------------------------------------
    // d3d11 proxy only (no effect on the d3d12 proxy)
    // ---------------------------------------------------------------------
    // Each repair targets one specific, provable cause of
    // "CreateUnorderedAccessView failed with E_INVALIDARG".
    bool d3d11InjectUavOnStructuredBuffers = true;  // add BIND_UNORDERED_ACCESS to structured buffers
    bool d3d11FixRawViewStride = true;              // stride 0 -> 4 + ALLOW_RAW_VIEWS for structured buffers
    bool d3d11InjectUavOnTextures = false;          // add BIND_UNORDERED_ACCESS to UAV-capable textures

// disableVtableHook: keep the proxy as a pure forwarder. No vtable patching of the real
// ID3D11Device happens, so no repair is possible - but the process is left bit-identical
// to a game that loaded the real d3d11.dll. Used to discriminate whether an anti-tamper
// reacts to the proxy's mere presence or specifically to the vtable modification.
bool d3d11DisableVtableHook = false;

    // Translate BGRA textures that need a UAV into the RGBA family.
    //
    // B8G8R8A8 has no typed UAV support on some 8-bit-era GPUs (measured: Intel HD 5500
    // returns typedUAV=NO for format 87), while R8G8B8A8_UNORM does. The two layouts are
    // byte-identical, so creating the texture as R8G8B8A8_TYPELESS and translating every
    // view to R8G8B8A8_UNORM preserves the float4 values a shader reads and writes; only the
    // byte labelling changes, and that labelling is invisible once all views agree.
    // Caveat: sRGB variants lose their sRGB behaviour, since only the UNORM RGBA format
    // supports typed UAVs on such hardware.
    bool d3d11TranslateBgraUav = true;

// aceQuiet: strip every observable side effect that is not strictly required for the
// UAV repair. When 1: no crash recorder (no first-in-line VEH), no log file on disk
// (Log() only reaches OutputDebugStringA), nothing written next to the game exe.
// Purpose: discriminate whether the embedded anti-cheat reacts to the proxy's
// instrumentation (VEH hook / log files) rather than to the wrapper objects themselves.
    int aceQuiet = 0;

// d3d11DisableDeviceWrapper: skip InstallDeviceWrapper entirely - the engine gets the
// real ID3D11Device pointer and sees bit-identical behaviour. Combined with
// D3D11DisableVtableHook=1 this is the pure-forwarder baseline used to bisect whether
// the embedded anti-cheat reacts to the wrapper objects or to something else.
    int d3d11DisableDeviceWrapper = 0;

// d3d11WrapperBypassFix: install the device wrapper but keep it as a pure forwarder -
// no BGRA->RGBA translation, no view-format rewrite, no CheckFormatSupport bit injection,
// no GetDesc masquerade. Bisects whether the anti-cheat reacts to the existence of the
// wrapper heap objects or to the behaviour deviation they introduce.
    int d3d11WrapperBypassFix = 0;

// d3d11DisableMasquerade: keep format translation + CheckFormatSupport fix, but skip
// MasqueradeStore/PatchHeapObj entirely - driver objects are returned unmodified.
// Bisects whether the embedded anti-cheat reacts to the vtable patching of REAL driver
// objects (integrity scan) rather than to the format behaviour itself.
    int d3d11DisableMasquerade = 0;

// d3d11InjectUavBit: 1 = CheckFormatSupport ORs the TYPED_UAV bit for translatable
// formats (BGRA). 0 = report the real driver answer untouched. Bisects whether the
// embedded anti-cheat cross-references capability bits against the real device.
    int d3d11InjectUavBit = 1;
};

// Set once in DllMain so the config loader can locate the ini next to the proxy DLL.
void ProxyConfigSetModule(HMODULE self);

// Overrides the ini file name (default "d3d12_proxy.ini"). Must be called before the
// first Cfg() call, i.e. from DllMain of each proxy flavour.
void ProxyConfigSetIniName(const wchar_t* iniName);

// Loads (or reloads) the config. Safe to call multiple times; the file is cached.
const ProxyConfig& Cfg();

// Parses "11_1" / "12_0" style strings; returns fallback when unparsable.
D3D_FEATURE_LEVEL ParseFeatureLevel(const wchar_t* s, D3D_FEATURE_LEVEL fallback);
D3D_SHADER_MODEL ParseShaderModel(const wchar_t* s, D3D_SHADER_MODEL fallback);
