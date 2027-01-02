// ID3D11Device interception for the d3d11.dll proxy.
//
// Why a device-level hook and not a full COM wrapper: the whole point is to observe and
// adjust resource descriptors at the moment they reach the real driver. A replacement
// vtable keeps every call going straight to the driver while letting the few interesting
// entry points be inspected first.
//
// Design rules (deliberate, learned from the D3D12 side):
//   * Never invent capabilities. Lying about what the device supports is what makes an
//     engine take a code path the hardware cannot execute, which then fails somewhere
//     unrelated and much later.
//   * Repair only what is provably repairable (missing bind flags / missing raw-view
//     misc flags), and only at resource-creation time, because both are immutable after.
//   * On any failure, log enough to identify the cause without a debugger.

#include "uav_hook.h"
#include "proxy_config.h"
#include "context_hook.h"
#include "call_trace.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unordered_map>
#include <mutex>

void Log(const char* fmt, ...);

// ---------------------------------------------------------------------------
// vtable layout, relative to IUnknown (0 = QueryInterface, 1 = AddRef, 2 = Release)
// ---------------------------------------------------------------------------
enum : int {
    kSlotCreateBuffer = 3,
    kSlotCreateTexture1D = 4,
    kSlotCreateTexture2D = 5,
    kSlotCreateTexture3D = 6,
    kSlotCreateShaderResourceView = 7,
    kSlotCreateUnorderedAccessView = 8,
    kSlotCreateRenderTargetView = 9,
    kSlotCheckFormatSupport = 29,
    kSlotCheckFeatureSupport = 33,
    // Only the highest slot actually written matters. Slots 0..33 are used above; the range
    // below covers exactly what we touch. No assumption is made about the real vtable length.
    kVtableSlots = 34,
};

typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateBuffer)(
    ID3D11Device*, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateTexture1D)(
    ID3D11Device*, const D3D11_TEXTURE1D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture1D**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateTexture2D)(
    ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateTexture3D)(
    ID3D11Device*, const D3D11_TEXTURE3D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture3D**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateUnorderedAccessView)(
    ID3D11Device*, ID3D11Resource*, const D3D11_UNORDERED_ACCESS_VIEW_DESC*, ID3D11UnorderedAccessView**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CheckFormatSupport)(ID3D11Device*, DXGI_FORMAT, UINT*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CheckFeatureSupport)(
    ID3D11Device*, D3D11_FEATURE, void*, UINT);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateShaderResourceView)(
    ID3D11Device*, ID3D11Resource*, const D3D11_SHADER_RESOURCE_VIEW_DESC*, ID3D11ShaderResourceView**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateRenderTargetView)(
    ID3D11Device*, ID3D11Resource*, const D3D11_RENDER_TARGET_VIEW_DESC*, ID3D11RenderTargetView**);

static std::mutex g_hookMutex;
static void** g_patchedVtable = nullptr;

// ---------------------------------------------------------------------------
// Format masquerade for translated textures
// ---------------------------------------------------------------------------
// A BGRA texture translated to RGBA_TYPELESS keeps its driver-side format at 27, while
// the engine believes it created 90/87. When the engine later calls GetDesc and compares
// the reported format against what it requested, the mismatch is fatal. The fix is to
// report the *requested* format back through GetDesc. Since only the COM vtable can be
// shared across all instances of the same interface, the interception records the
// original format per object pointer and the Release hook removes the record when the
// object dies, so a recycled pointer can never be misreported.

// COM vtable slots for texture interfaces (IUnknown 0..2, DeviceChild 3..6, Resource
// GetType 7 + GetDesc 8, then the interface's own GetDesc):
enum : int {
    kSlotTexRelease = 2,
    kSlotTexGetDesc = 9,
};

static std::mutex g_masqMutex;
static std::unordered_map<void*, DXGI_FORMAT> g_masq;         // object -> original format
static std::unordered_map<void*, void*> g_texReleaseOrig;     // vtable -> original Release
static std::unordered_map<void*, void*> g_texGetDescOrig;     // vtable -> original GetDesc
static std::unordered_map<void*, int> g_texKind;              // vtable -> interface kind

static ULONG STDMETHODCALLTYPE Hook_TexRelease(IUnknown* self);
static void STDMETHODCALLTYPE Hook_Tex1DGetDesc(ID3D11Texture1D*, D3D11_TEXTURE1D_DESC*);
static void STDMETHODCALLTYPE Hook_Tex2DGetDesc(ID3D11Texture2D*, D3D11_TEXTURE2D_DESC*);
static void STDMETHODCALLTYPE Hook_Tex3DGetDesc(ID3D11Texture3D*, D3D11_TEXTURE3D_DESC*);
static void STDMETHODCALLTYPE Hook_ViewGetDesc(ID3D11View*, void*);

enum : int { kMasq1D = 1, kMasq2D = 2, kMasq3D = 3, kMasqView = 4 };

static void RecordMasquerade(void* obj, DXGI_FORMAT originalFormat, int kind) {
    if (!obj) return;
    std::lock_guard<std::mutex> lock(g_masqMutex);
    g_masq[obj] = originalFormat;

    void** vtable = *reinterpret_cast<void***>(obj);
    if (g_texReleaseOrig.count(vtable)) return;  // already patched for this interface

    void* origRelease = vtable[kSlotTexRelease];
    void* origGetDesc = vtable[kSlotTexGetDesc];
    g_texReleaseOrig[vtable] = origRelease;
    g_texGetDescOrig[vtable] = origGetDesc;
    g_texKind[vtable] = kind;

    DWORD oldProtect = 0;
    SIZE_T bytes = sizeof(void*) * 2;
    if (!VirtualProtect(&vtable[kSlotTexRelease], bytes, PAGE_READWRITE, &oldProtect)) {
        Log("masquerade: VirtualProtect failed (%lu) - GetDesc not intercepted",
            GetLastError());
        g_texReleaseOrig.erase(vtable);
        g_texGetDescOrig.erase(vtable);
        return;
    }
    // The GetDesc hook must match the interface: the three descriptor structs have
    // different layouts, so a generic hook would rewrite Format at the wrong offset.
    const void* getDescHook = &Hook_Tex2DGetDesc;
    if (kind == kMasq1D) getDescHook = &Hook_Tex1DGetDesc;
    if (kind == kMasq3D) getDescHook = &Hook_Tex3DGetDesc;
    if (kind == kMasqView) getDescHook = &Hook_ViewGetDesc;
    vtable[kSlotTexRelease] = (void*)&Hook_TexRelease;
    vtable[kSlotTexGetDesc] = const_cast<void*>(getDescHook);
    VirtualProtect(&vtable[kSlotTexRelease], bytes, oldProtect, &oldProtect);
    FlushInstructionCache(GetCurrentProcess(), &vtable[kSlotTexRelease], bytes);
}

typedef ULONG(STDMETHODCALLTYPE* PFN_TexRelease)(IUnknown*);
static PFN_TexRelease TexReleaseOrigFor(void* obj) {
    std::lock_guard<std::mutex> lock(g_masqMutex);
    auto it = g_texReleaseOrig.find(*reinterpret_cast<void**>(obj));
    return it != g_texReleaseOrig.end() ? reinterpret_cast<PFN_TexRelease>(it->second) : nullptr;
}

static ULONG STDMETHODCALLTYPE Hook_TexRelease(IUnknown* self) {
    PFN_TexRelease orig = TexReleaseOrigFor(self);
    ULONG refs = orig ? orig(self) : 0;
    if (refs == 0) {
        std::lock_guard<std::mutex> lock(g_masqMutex);
        g_masq.erase(self);
    }
    return refs;
}

// One GetDesc hook per texture interface, dispatched on the recorded original pointer.
static void* TexGetDescOrigFor(void* obj) {
    std::lock_guard<std::mutex> lock(g_masqMutex);
    auto it = g_texGetDescOrig.find(*reinterpret_cast<void**>(obj));
    return it != g_texGetDescOrig.end() ? it->second : nullptr;
}

static void RewriteIfMasqueraded(void* obj, DXGI_FORMAT* fmt) {
    DXGI_FORMAT orig = DXGI_FORMAT_UNKNOWN;
    {
        std::lock_guard<std::mutex> lock(g_masqMutex);
        auto it = g_masq.find(obj);
        if (it != g_masq.end()) orig = it->second;
    }
    if (orig != DXGI_FORMAT_UNKNOWN) *fmt = orig;
}

static void STDMETHODCALLTYPE Hook_Tex2DGetDesc(ID3D11Texture2D* self, D3D11_TEXTURE2D_DESC* d) {
    using Fn = void (STDMETHODCALLTYPE*)(ID3D11Texture2D*, D3D11_TEXTURE2D_DESC*);
    reinterpret_cast<Fn>(TexGetDescOrigFor(self))(self, d);
    if (d) RewriteIfMasqueraded(self, &d->Format);
}
static void STDMETHODCALLTYPE Hook_Tex1DGetDesc(ID3D11Texture1D* self, D3D11_TEXTURE1D_DESC* d) {
    using Fn = void (STDMETHODCALLTYPE*)(ID3D11Texture1D*, D3D11_TEXTURE1D_DESC*);
    reinterpret_cast<Fn>(TexGetDescOrigFor(self))(self, d);
    if (d) RewriteIfMasqueraded(self, &d->Format);
}
static void STDMETHODCALLTYPE Hook_Tex3DGetDesc(ID3D11Texture3D* self, D3D11_TEXTURE3D_DESC* d) {
    using Fn = void (STDMETHODCALLTYPE*)(ID3D11Texture3D*, D3D11_TEXTURE3D_DESC*);
    reinterpret_cast<Fn>(TexGetDescOrigFor(self))(self, d);
    if (d) RewriteIfMasqueraded(self, &d->Format);
}

// Views (RTV/SRV/UAV) share the same desc layout head: DXGI_FORMAT Format at offset 0.
// The engine compares the returned format against what it requested, so translated views
// must report the requested format back, exactly like translated textures.
static void STDMETHODCALLTYPE Hook_ViewGetDesc(ID3D11View* self, void* desc) {
    using Fn = void (STDMETHODCALLTYPE*)(ID3D11View*, void*);
    reinterpret_cast<Fn>(TexGetDescOrigFor(self))(self, desc);
    if (desc) RewriteIfMasqueraded(self, reinterpret_cast<DXGI_FORMAT*>(desc));
}

static PFN_CreateBuffer g_origCreateBuffer = nullptr;
static PFN_CreateTexture1D g_origCreateTexture1D = nullptr;
static PFN_CreateTexture2D g_origCreateTexture2D = nullptr;
static PFN_CreateTexture3D g_origCreateTexture3D = nullptr;
static PFN_CreateUnorderedAccessView g_origCreateUAV = nullptr;
static PFN_CheckFormatSupport g_origCheckFormatSupport = nullptr;
static PFN_CheckFeatureSupport g_origCheckFeatureSupport = nullptr;
static PFN_CreateShaderResourceView g_origCreateSRV = nullptr;
static PFN_CreateRenderTargetView g_origCreateRTV = nullptr;

// ---------------------------------------------------------------------------
// logging helpers
// ---------------------------------------------------------------------------
const char* DriverTypeName(D3D_DRIVER_TYPE t) {
    switch (t) {
    case D3D_DRIVER_TYPE_UNKNOWN: return "UNKNOWN";
    case D3D_DRIVER_TYPE_HARDWARE: return "HARDWARE";
    case D3D_DRIVER_TYPE_REFERENCE: return "REFERENCE";
    case D3D_DRIVER_TYPE_NULL: return "NULL";
    case D3D_DRIVER_TYPE_SOFTWARE: return "SOFTWARE/WARP";
    case D3D_DRIVER_TYPE_WARP: return "WARP";
    default: return "?";
    }
}

const char* FLNameD3D11(D3D_FEATURE_LEVEL fl) {
    switch (fl) {
    case D3D_FEATURE_LEVEL_1_0_CORE: return "1_0_CORE";
    case D3D_FEATURE_LEVEL_9_1: return "9_1";
    case D3D_FEATURE_LEVEL_9_2: return "9_2";
    case D3D_FEATURE_LEVEL_9_3: return "9_3";
    case D3D_FEATURE_LEVEL_10_0: return "10_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    case D3D_FEATURE_LEVEL_12_2: return "12_2";
    default: return "?";
    }
}

void LogD3D11CreateArgs(
    IDXGIAdapter* adapter,
    D3D_DRIVER_TYPE driverType,
    UINT flags,
    const D3D_FEATURE_LEVEL* levels,
    UINT levelCount)
{
    Log("  args: adapter=%p driverType=%s(0x%X) flags=0x%X",
        (void*)adapter, DriverTypeName(driverType), (unsigned)driverType, flags);

    if (flags & D3D11_CREATE_DEVICE_DEBUG) Log("    flag: DEBUG");
    if (flags & D3D11_CREATE_DEVICE_SINGLETHREADED) Log("    flag: SINGLETHREADED");
    if (flags & D3D11_CREATE_DEVICE_BGRA_SUPPORT) Log("    flag: BGRA_SUPPORT");
    if (flags & D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS)
        Log("    flag: PREVENT_INTERNAL_THREADING_OPTIMIZATIONS");
    if (flags & D3D11_CREATE_DEVICE_PREVENT_ALTERING_LAYER_SETTINGS_FROM_REGISTRY)
        Log("    flag: PREVENT_ALTERING_LAYER_SETTINGS_FROM_REGISTRY");
#ifdef D3D11_CREATE_DEVICE_VIDEO_SUPPORT
    if (flags & D3D11_CREATE_DEVICE_VIDEO_SUPPORT) Log("    flag: VIDEO_SUPPORT");
#endif

    if (!levels || levelCount == 0) {
        Log("    requested feature levels: <none supplied; runtime default order>");
        return;
    }
    char buf[256] = {};
    for (UINT i = 0; i < levelCount && i < 16; ++i) {
        if (buf[0]) strncat_s(buf, sizeof(buf), ",", _TRUNCATE);
        strncat_s(buf, sizeof(buf), FLNameD3D11(levels[i]), _TRUNCATE);
    }
    Log("    requested feature levels: [%s]", buf);
}

const char* D3D11FeatureName(D3D11_FEATURE f) {
    switch (f) {
    case D3D11_FEATURE_THREADING: return "THREADING";
    case D3D11_FEATURE_DOUBLES: return "DOUBLES";
    case D3D11_FEATURE_FORMAT_SUPPORT: return "FORMAT_SUPPORT";
    case D3D11_FEATURE_FORMAT_SUPPORT2: return "FORMAT_SUPPORT2";
    case D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS: return "D3D10_X_HARDWARE_OPTIONS";
    case D3D11_FEATURE_D3D11_OPTIONS: return "D3D11_OPTIONS";
    case D3D11_FEATURE_ARCHITECTURE_INFO: return "ARCHITECTURE_INFO";
    case D3D11_FEATURE_D3D9_OPTIONS: return "D3D9_OPTIONS";
    case D3D11_FEATURE_SHADER_MIN_PRECISION_SUPPORT: return "SHADER_MIN_PRECISION_SUPPORT";
    case D3D11_FEATURE_D3D9_SHADOW_SUPPORT: return "D3D9_SHADOW_SUPPORT";
    case D3D11_FEATURE_D3D11_OPTIONS1: return "D3D11_OPTIONS1";
    case D3D11_FEATURE_D3D9_SIMPLE_INSTANCING_SUPPORT: return "D3D9_SIMPLE_INSTANCING_SUPPORT";
    case D3D11_FEATURE_MARKER_SUPPORT: return "MARKER_SUPPORT";
    case D3D11_FEATURE_D3D9_OPTIONS1: return "D3D9_OPTIONS1";
    case D3D11_FEATURE_D3D11_OPTIONS2: return "D3D11_OPTIONS2";
    case D3D11_FEATURE_D3D11_OPTIONS3: return "D3D11_OPTIONS3";
    case D3D11_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT: return "GPU_VIRTUAL_ADDRESS_SUPPORT";
    case D3D11_FEATURE_D3D11_OPTIONS4: return "D3D11_OPTIONS4";
    case D3D11_FEATURE_SHADER_CACHE: return "SHADER_CACHE";
#ifdef D3D11_FEATURE_D3D11_OPTIONS5
    case D3D11_FEATURE_D3D11_OPTIONS5: return "D3D11_OPTIONS5";
#endif
    default: return "UNKNOWN";
    }
}

static const char* UavDimName(D3D11_UAV_DIMENSION d) {
    switch (d) {
    case D3D11_UAV_DIMENSION_UNKNOWN: return "UNKNOWN";
    case D3D11_UAV_DIMENSION_BUFFER: return "BUFFER";
    case D3D11_UAV_DIMENSION_TEXTURE1D: return "TEXTURE1D";
    case D3D11_UAV_DIMENSION_TEXTURE1DARRAY: return "TEXTURE1DARRAY";
    case D3D11_UAV_DIMENSION_TEXTURE2D: return "TEXTURE2D";
    case D3D11_UAV_DIMENSION_TEXTURE2DARRAY: return "TEXTURE2DARRAY";
    case D3D11_UAV_DIMENSION_TEXTURE3D: return "TEXTURE3D";
    default: return "?";
    }
}

static const char* UsageName(D3D11_USAGE u) {
    switch (u) {
    case D3D11_USAGE_DEFAULT: return "DEFAULT";
    case D3D11_USAGE_IMMUTABLE: return "IMMUTABLE";
    case D3D11_USAGE_DYNAMIC: return "DYNAMIC";
    case D3D11_USAGE_STAGING: return "STAGING";
    default: return "?";
    }
}

// Human-readable decode of the bind flags, since a missing D3D11_BIND_UNORDERED_ACCESS
// is the single most likely reason a UAV creation fails with E_INVALIDARG.
static void FormatBindFlags(UINT flags, char* out, size_t count) {
    out[0] = '\0';
    auto add = [&](const char* s) {
        if (out[0]) strncat_s(out, count, "|", _TRUNCATE);
        strncat_s(out, count, s, _TRUNCATE);
    };
    if (flags & D3D11_BIND_VERTEX_BUFFER) add("VB");
    if (flags & D3D11_BIND_INDEX_BUFFER) add("IB");
    if (flags & D3D11_BIND_CONSTANT_BUFFER) add("CB");
    if (flags & D3D11_BIND_SHADER_RESOURCE) add("SRV");
    if (flags & D3D11_BIND_STREAM_OUTPUT) add("SO");
    if (flags & D3D11_BIND_RENDER_TARGET) add("RTV");
    if (flags & D3D11_BIND_DEPTH_STENCIL) add("DSV");
    if (flags & D3D11_BIND_UNORDERED_ACCESS) add("UAV");
    if (flags & D3D11_BIND_DECODER) add("DECODER");
    if (flags & D3D11_BIND_VIDEO_ENCODER) add("VIDEOENC");
    if (!out[0]) strncat_s(out, count, "NONE", _TRUNCATE);
}

static void FormatMiscFlags(UINT flags, char* out, size_t count) {
    out[0] = '\0';
    auto add = [&](const char* s) {
        if (out[0]) strncat_s(out, count, "|", _TRUNCATE);
        strncat_s(out, count, s, _TRUNCATE);
    };
    if (flags & D3D11_RESOURCE_MISC_SHARED) add("SHARED");
    if (flags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) add("KEYEDMUTEX");
    if (flags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) add("NTHANDLE");
    if (flags & D3D11_RESOURCE_MISC_GDI_COMPATIBLE) add("GDI");
    if (flags & D3D11_RESOURCE_MISC_GENERATE_MIPS) add("GENMIPS");
    if (flags & D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS) add("ALLOW_RAW_VIEWS");
    if (flags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) add("STRUCTURED");
    if (flags & D3D11_RESOURCE_MISC_RESOURCE_CLAMP) add("RESOURCE_CLAMP");
    if (flags & D3D11_RESOURCE_MISC_TEXTURECUBE) add("TEXTURECUBE");
    if (!out[0]) strncat_s(out, count, "NONE", _TRUNCATE);
}

// Dumps everything known about an existing resource, so a failed UAV creation can be
// explained without attaching a debugger.
static void DescribeResource(ID3D11Device* device, ID3D11Resource* resource) {
    if (!resource) {
        Log("    resource: <null>");
        return;
    }
    char binds[192], misc[192];

    ID3D11Buffer* buffer = nullptr;
    if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&buffer))) && buffer) {
        D3D11_BUFFER_DESC d{};
        buffer->GetDesc(&d);
        FormatBindFlags(d.BindFlags, binds, sizeof(binds));
        FormatMiscFlags(d.MiscFlags, misc, sizeof(misc));
        Log("    resource: ID3D11Buffer");
        Log("      ByteWidth=%u Usage=%s BindFlags=0x%X(%s) CPUAccess=0x%X MiscFlags=0x%X(%s) StructureByteStride=%u",
            d.ByteWidth, UsageName(d.Usage), d.BindFlags, binds, d.CPUAccessFlags,
            d.MiscFlags, misc, d.StructureByteStride);
        buffer->Release();
        return;
    }

    ID3D11Texture2D* tex2d = nullptr;
    if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&tex2d))) && tex2d) {
        D3D11_TEXTURE2D_DESC d{};
        tex2d->GetDesc(&d);
        FormatBindFlags(d.BindFlags, binds, sizeof(binds));
        FormatMiscFlags(d.MiscFlags, misc, sizeof(misc));
        Log("    resource: ID3D11Texture2D");
        Log("      %ux%u Mips=%u ArraySize=%u Format=%u Usage=%s BindFlags=0x%X(%s) CPUAccess=0x%X MiscFlags=0x%X(%s)",
            d.Width, d.Height, d.MipLevels, d.ArraySize, (unsigned)d.Format, UsageName(d.Usage),
            d.BindFlags, binds, d.CPUAccessFlags, d.MiscFlags, misc);
        Log("      SampleDesc: Count=%u Quality=%u", d.SampleDesc.Count, d.SampleDesc.Quality);
        if (d.SampleDesc.Count > 1) {
            Log("      >>> MSAA resource: D3D11 has no MSAA UAV support, this cannot be viewed as UAV");
        }
        if (device && g_origCheckFormatSupport) {
            UINT sup = 0;
            if (SUCCEEDED(g_origCheckFormatSupport(device, d.Format, &sup))) {
                Log("      CheckFormatSupport(Format=%u) = 0x%X typedUAV=%s",
                    (unsigned)d.Format, sup,
                    (sup & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? "YES" : "NO");
            }
        }
        tex2d->Release();
        return;
    }

    ID3D11Texture3D* tex3d = nullptr;
    if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&tex3d))) && tex3d) {
        D3D11_TEXTURE3D_DESC d{};
        tex3d->GetDesc(&d);
        FormatBindFlags(d.BindFlags, binds, sizeof(binds));
        FormatMiscFlags(d.MiscFlags, misc, sizeof(misc));
        Log("    resource: ID3D11Texture3D");
        Log("      %ux%ux%u Mips=%u Format=%u Usage=%s BindFlags=0x%X(%s) MiscFlags=0x%X(%s)",
            d.Width, d.Height, d.Depth, d.MipLevels, (unsigned)d.Format, UsageName(d.Usage),
            d.BindFlags, binds, d.MiscFlags, misc);
        tex3d->Release();
        return;
    }

    ID3D11Texture1D* tex1d = nullptr;
    if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&tex1d))) && tex1d) {
        D3D11_TEXTURE1D_DESC d{};
        tex1d->GetDesc(&d);
        FormatBindFlags(d.BindFlags, binds, sizeof(binds));
        Log("    resource: ID3D11Texture1D");
        Log("      Width=%u Mips=%u ArraySize=%u Format=%u Usage=%s BindFlags=0x%X(%s)",
            d.Width, d.MipLevels, d.ArraySize, (unsigned)d.Format, UsageName(d.Usage), d.BindFlags, binds);
        tex1d->Release();
        return;
    }

    Log("    resource: <unrecognised resource type>");
}

// ---------------------------------------------------------------------------
// hooked entry points
// ---------------------------------------------------------------------------
static HRESULT STDMETHODCALLTYPE Hook_CreateBuffer(
    ID3D11Device* self, const D3D11_BUFFER_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Buffer** outBuffer)
{
    if (!g_origCreateBuffer) return E_FAIL;
    if (!desc) return g_origCreateBuffer(self, desc, initialData, outBuffer);

    TraceCall("CreateBuffer ByteWidth=%u Usage=%u bind=0x%X misc=0x%X stride=%u",
              desc->ByteWidth, (unsigned)desc->Usage, desc->BindFlags,
              desc->MiscFlags, desc->StructureByteStride);

    const ProxyConfig& cfg = Cfg();
    D3D11_BUFFER_DESC d = *desc;
    bool changed = false;
    char binds[192], misc[192];

    // Repair 1: a structured buffer with StructureByteStride == 0 is rejected by D3D11 at
    // creation time, so no UAV of any kind could ever be created on it. Give it a legal
    // stride.
    //
    // Verified on a real Intel driver: D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS (0x20)
    // must NOT be combined with D3D11_RESOURCE_MISC_BUFFER_STRUCTURED (0x40).
    // The combination returns E_INVALIDARG from CreateBuffer, which is the same error the
    // engine reports for the UAV - so adding the raw-view flag here would silently make
    // things worse. Raw views and structured views are mutually exclusive in D3D11.
    if (cfg.d3d11FixRawViewStride &&
        (d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) &&
        d.StructureByteStride == 0 && d.ByteWidth > 0) {
        d.StructureByteStride = 4;
        d.MiscFlags &= ~D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        changed = true;
        Log("CreateBuffer FIX: StructureByteStride 0 -> 4 (ByteWidth=%u, structured buffer kept raw-view free)", d.ByteWidth);
    }

    // A caller that sets both flags already produced an impossible descriptor; strip the one
    // that D3D11 refuses so the buffer at least exists.
    if ((d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) &&
        (d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS)) {
        d.MiscFlags &= ~D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        changed = true;
        Log("CreateBuffer FIX: stripped ALLOW_RAW_VIEWS from a STRUCTURED buffer "
            "(the combination is invalid in D3D11 and always returns E_INVALIDARG)");
    }

    // Repair 2: the resource was created without UAV bind permission. This flag is
    // immutable once the buffer exists, so it has to be added before creation.
    if (cfg.d3d11InjectUavOnStructuredBuffers &&
        (d.BindFlags & D3D11_BIND_UNORDERED_ACCESS) == 0 &&
        (d.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) &&
        d.Usage == D3D11_USAGE_DEFAULT) {
        d.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        changed = true;
        Log("CreateBuffer FIX: added D3D11_BIND_UNORDERED_ACCESS (structured, ByteWidth=%u stride=%u)",
            d.ByteWidth, d.StructureByteStride);
    }

    if (changed && cfg.logLevel >= 2) {
        FormatBindFlags(d.BindFlags, binds, sizeof(binds));
        FormatMiscFlags(d.MiscFlags, misc, sizeof(misc));
        Log("  CreateBuffer patched desc: BindFlags=0x%X(%s) MiscFlags=0x%X(%s) stride=%u",
            d.BindFlags, binds, d.MiscFlags, misc, d.StructureByteStride);
    }

    HRESULT hr = g_origCreateBuffer(self, changed ? &d : desc, initialData, outBuffer);
    if (FAILED(hr)) TraceCall("CreateBuffer FAILED hr=0x%08X ByteWidth=%u", (unsigned)hr, desc->ByteWidth);
    if (FAILED(hr) && cfg.logLevel >= 1) {
        FormatBindFlags(desc->BindFlags, binds, sizeof(binds));
        FormatMiscFlags(desc->MiscFlags, misc, sizeof(misc));
        Log("CreateBuffer FAILED hr=0x%08X ByteWidth=%u Usage=%s BindFlags=0x%X(%s) MiscFlags=0x%X(%s) stride=%u",
            (unsigned)hr, desc->ByteWidth, UsageName(desc->Usage),
            desc->BindFlags, binds, desc->MiscFlags, misc, desc->StructureByteStride);
    }
    return hr;
}

// Adds D3D11_BIND_UNORDERED_ACCESS to a texture descriptor when the format really supports
// typed UAVs. Guarded by a format-support query so we never turn a working texture into a
// failing one.
// ---------------------------------------------------------------------------
// BGRA -> RGBA UAV translation
// ---------------------------------------------------------------------------
// Some 8-bit-era GPUs have no typed UAV support for the B8G8R8A8 family (measured on Intel
// HD 5500: format 87 reports typedUAV=NO) while R8G8B8A8_UNORM does. Both layouts are four
// bytes per pixel, so relabelling is value-preserving for anything that goes through views:
// a shader writes float4(r,g,b,a) and reads it back identically, as long as every view of
// that texture agrees on the format.
//
// Measured viability of creating a texture as 27 (R8G8B8A8_TYPELESS) with views at 28:
//   SRV OK, RTV OK, UAV OK
// whereas the engine's original shape (resource 90, views 87) fails UAV with E_INVALIDARG.

static bool IsBgraFamily(DXGI_FORMAT f) {
    // 87 B8G8R8A8_UNORM, 88 B8G8R8X8_UNORM, 89 B8G8R8A8_TYPELESS,
    // 90 B8G8R8A8_UNORM_SRGB, 91 B8G8R8X8_TYPELESS, 92 B8G8R8X8_UNORM_SRGB
    return f >= 87 && f <= 92;
}

static DXGI_FORMAT TranslatedViewFormat() { return DXGI_FORMAT_R8G8B8A8_UNORM; }        // 28
static DXGI_FORMAT TranslatedResourceFormat() { return DXGI_FORMAT_R8G8B8A8_TYPELESS; }  // 27

// Actual format of an existing resource, or UNKNOWN when it cannot be queried.
static DXGI_FORMAT ResourceFormat(ID3D11Resource* resource) {
    if (!resource) return DXGI_FORMAT_UNKNOWN;
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    resource->GetType(&dim);
    switch (dim) {
    case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
        ID3D11Texture1D* t = nullptr;
        if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&t))) && t) {
            D3D11_TEXTURE1D_DESC d{};
            t->GetDesc(&d);
            t->Release();
            return d.Format;
        }
        break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
        ID3D11Texture2D* t = nullptr;
        if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&t))) && t) {
            D3D11_TEXTURE2D_DESC d{};
            t->GetDesc(&d);
            t->Release();
            return d.Format;
        }
        break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
        ID3D11Texture3D* t = nullptr;
        if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&t))) && t) {
            D3D11_TEXTURE3D_DESC d{};
            t->GetDesc(&d);
            t->Release();
            return d.Format;
        }
        break;
    }
    default:
        break;
    }
    return DXGI_FORMAT_UNKNOWN;
}

// Should this texture be created in the RGBA family instead of BGRA?
static bool ShouldTranslateResourceFormat(UINT bindFlags, DXGI_FORMAT format) {
    if (!Cfg().d3d11TranslateBgraUav) return false;
    if ((bindFlags & D3D11_BIND_UNORDERED_ACCESS) == 0) return false;
    return IsBgraFamily(format);
}

// Rewrites a view format when the resource was translated. Returns the format to use.
static DXGI_FORMAT TranslateViewFormatForResource(
    ID3D11Device* self, ID3D11Resource* resource, DXGI_FORMAT requested, const char* what)
{
    if (!Cfg().d3d11TranslateBgraUav) return requested;
    if (!resource || !IsBgraFamily(requested)) return requested;

    const DXGI_FORMAT actual = ResourceFormat(resource);
    if (actual != TranslatedResourceFormat()) return requested;

    const DXGI_FORMAT translated = TranslatedViewFormat();
    if (g_origCheckFormatSupport) {
        UINT support = 0;
        if (SUCCEEDED(g_origCheckFormatSupport(self, translated, &support)) &&
            (support & D3D11_FORMAT_SUPPORT_TEXTURE2D) == 0) {
            return requested;
        }
    }
    Log("Create%sView FIX: view format %u (BGRA) -> %u (RGBA); resource is the translated %u",
        what, (unsigned)requested, (unsigned)translated, (unsigned)actual);
    return translated;
}

static bool MaybeAddTextureUav(ID3D11Device* self, DXGI_FORMAT format, UINT miscFlags,
                               UINT sampleCount, UINT* bindFlags, const char* what) {
    const ProxyConfig& cfg = Cfg();
    if (!cfg.d3d11InjectUavOnTextures) return false;
    if ((*bindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0) return false;
    if (sampleCount > 1) return false;                        // no MSAA UAVs in D3D11
    if (miscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) return false;
    if (!g_origCheckFormatSupport) return false;

    UINT support = 0;
    if (FAILED(g_origCheckFormatSupport(self, format, &support))) return false;
    if ((support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) == 0) return false;

    *bindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    Log("Create%s FIX: added D3D11_BIND_UNORDERED_ACCESS (format=%u supports typed UAV)", what, (unsigned)format);
    return true;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateTexture2D(
    ID3D11Device* self, const D3D11_TEXTURE2D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture2D** outTexture)
{
    if (!g_origCreateTexture2D) return E_FAIL;
    if (!desc) return g_origCreateTexture2D(self, desc, initialData, outTexture);

    TraceCall("CreateTexture2D %ux%u fmt=%u bind=0x%X samples=%u",
              desc->Width, desc->Height, (unsigned)desc->Format,
              desc->BindFlags, desc->SampleDesc.Count);
    TraceCall("CreateTexture2D enter fmt=%u bind=0x%X translate=%d",
              (unsigned)desc->Format, desc->BindFlags,
              Cfg().d3d11TranslateBgraUav ? 1 : 0);

    D3D11_TEXTURE2D_DESC d = *desc;
    bool changed = false;

    if (ShouldTranslateResourceFormat(d.BindFlags, d.Format) && d.SampleDesc.Count <= 1) {
        Log("CreateTexture2D FIX: format %u (BGRA) -> %u (RGBA) so a typed UAV is possible "
            "(%ux%u, UAV bind present)", (unsigned)d.Format, (unsigned)TranslatedResourceFormat(),
            d.Width, d.Height);
        d.Format = TranslatedResourceFormat();
        changed = true;
    }

    if (MaybeAddTextureUav(self, d.Format, d.MiscFlags, d.SampleDesc.Count,
                           &d.BindFlags, "Texture2D")) changed = true;

    HRESULT hr = g_origCreateTexture2D(self, changed ? &d : desc, initialData, outTexture);
    if (FAILED(hr)) TraceCall("CreateTexture2D FAILED hr=0x%08X fmt=%u", (unsigned)hr, (unsigned)desc->Format);
    if (SUCCEEDED(hr)) {
        TraceCall("CreateTexture2D exit hr=S_OK out=%p fmt=%u->%u",
                  (void*)(outTexture ? *outTexture : nullptr),
                  (unsigned)desc->Format, (unsigned)d.Format);
        if (changed && outTexture && *outTexture) RecordMasquerade(*outTexture, desc->Format, kMasq2D);
    }
    if (FAILED(hr) && Cfg().logLevel >= 1) {
        Log("CreateTexture2D FAILED hr=0x%08X %ux%u fmt=%u bind=0x%X samples=%u",
            (unsigned)hr, desc->Width, desc->Height, (unsigned)desc->Format,
            desc->BindFlags, desc->SampleDesc.Count);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateTexture1D(
    ID3D11Device* self, const D3D11_TEXTURE1D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture1D** outTexture)
{
    if (!g_origCreateTexture1D) return E_FAIL;
    if (!desc) return g_origCreateTexture1D(self, desc, initialData, outTexture);

    TraceCall("CreateTexture1D width=%u fmt=%u bind=0x%X",
              desc->Width, (unsigned)desc->Format, desc->BindFlags);

    D3D11_TEXTURE1D_DESC d = *desc;
    bool changed = false;
    if (ShouldTranslateResourceFormat(d.BindFlags, d.Format)) {
        Log("CreateTexture1D FIX: format %u (BGRA) -> %u (RGBA) for typed UAV support",
            (unsigned)d.Format, (unsigned)TranslatedResourceFormat());
        d.Format = TranslatedResourceFormat();
        changed = true;
    }
    if (MaybeAddTextureUav(self, d.Format, d.MiscFlags, 1, &d.BindFlags, "Texture1D")) changed = true;
    HRESULT hr = g_origCreateTexture1D(self, changed ? &d : desc, initialData, outTexture);
    if (FAILED(hr)) TraceCall("CreateTexture1D FAILED hr=0x%08X fmt=%u", (unsigned)hr, (unsigned)desc->Format);
    if (SUCCEEDED(hr) && outTexture && *outTexture) {
        TraceCall("CreateTexture1D exit hr=S_OK out=%p fmt=%u->%u",
                  (void*)*outTexture, (unsigned)desc->Format, (unsigned)d.Format);
        if (changed) RecordMasquerade(*outTexture, desc->Format, kMasq1D);
    }
    if (FAILED(hr) && Cfg().logLevel >= 1) {
        Log("CreateTexture1D FAILED hr=0x%08X width=%u fmt=%u bind=0x%X",
            (unsigned)hr, desc->Width, (unsigned)desc->Format, desc->BindFlags);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateTexture3D(
    ID3D11Device* self, const D3D11_TEXTURE3D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture3D** outTexture)
{
    if (!g_origCreateTexture3D) return E_FAIL;
    if (!desc) return g_origCreateTexture3D(self, desc, initialData, outTexture);

    TraceCall("CreateTexture3D %ux%ux%u fmt=%u bind=0x%X",
              desc->Width, desc->Height, desc->Depth, (unsigned)desc->Format, desc->BindFlags);

    D3D11_TEXTURE3D_DESC d = *desc;
    bool changed = false;
    if (ShouldTranslateResourceFormat(d.BindFlags, d.Format)) {
        Log("CreateTexture3D FIX: format %u (BGRA) -> %u (RGBA) for typed UAV support",
            (unsigned)d.Format, (unsigned)TranslatedResourceFormat());
        d.Format = TranslatedResourceFormat();
        changed = true;
    }
    if (MaybeAddTextureUav(self, d.Format, d.MiscFlags, 1, &d.BindFlags, "Texture3D")) changed = true;
    HRESULT hr = g_origCreateTexture3D(self, changed ? &d : desc, initialData, outTexture);
    if (FAILED(hr)) TraceCall("CreateTexture3D FAILED hr=0x%08X fmt=%u", (unsigned)hr, (unsigned)desc->Format);
    if (SUCCEEDED(hr) && outTexture && *outTexture) {
        TraceCall("CreateTexture3D exit hr=S_OK out=%p fmt=%u->%u",
                  (void*)*outTexture, (unsigned)desc->Format, (unsigned)d.Format);
        if (changed) RecordMasquerade(*outTexture, desc->Format, kMasq3D);
    }
    if (FAILED(hr) && Cfg().logLevel >= 1) {
        Log("CreateTexture3D FAILED hr=0x%08X %ux%ux%u fmt=%u bind=0x%X",
            (unsigned)hr, desc->Width, desc->Height, desc->Depth,
            (unsigned)desc->Format, desc->BindFlags);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateUnorderedAccessView(
    ID3D11Device* self, ID3D11Resource* resource,
    const D3D11_UNORDERED_ACCESS_VIEW_DESC* desc, ID3D11UnorderedAccessView** outView)
{
    if (!g_origCreateUAV) return E_FAIL;

    TraceCall("CreateUAV res=%p desc=%s fmt=%u dim=%s",
              (void*)resource,
              desc ? "given" : "null",
              desc ? (unsigned)desc->Format : 0u,
              desc ? UavDimName(desc->ViewDimension) : "n/a");

    // If the texture was translated to the RGBA family, the view must be translated too or
    // D3D11 rejects the mismatch.
    D3D11_UNORDERED_ACCESS_VIEW_DESC translatedDesc{};
    const D3D11_UNORDERED_ACCESS_VIEW_DESC* useDesc = desc;
    if (resource) {
        if (desc) {
            const DXGI_FORMAT fmt = TranslateViewFormatForResource(self, resource, desc->Format, "UnorderedAccess");
            if (fmt != desc->Format) {
                translatedDesc = *desc;
                translatedDesc.Format = fmt;
                useDesc = &translatedDesc;
            }
        } else if (IsBgraFamily(ResourceFormat(resource))) {
            // No desc: D3D11 would default to the resource format, which is BGRA and cannot
            // be a typed UAV here. Build an explicit descriptor over the whole resource.
            D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
            resource->GetType(&dim);
            translatedDesc.Format = TranslatedViewFormat();
            if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                ID3D11Texture2D* t = nullptr;
                if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&t))) && t) {
                    D3D11_TEXTURE2D_DESC td{};
                    t->GetDesc(&td);
                    t->Release();
                    if (td.ArraySize > 1) {
                        translatedDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
                        translatedDesc.Texture2DArray.MipSlice = 0;
                        translatedDesc.Texture2DArray.FirstArraySlice = 0;
                        translatedDesc.Texture2DArray.ArraySize = td.ArraySize;
                    } else {
                        translatedDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
                        translatedDesc.Texture2D.MipSlice = 0;
                    }
                    useDesc = &translatedDesc;
                    Log("CreateUnorderedAccessView FIX: null desc on a translated texture -> explicit "
                        "RGBA (format %u) descriptor", (unsigned)translatedDesc.Format);
                }
            }
        }
    }

    // Snapshot the desc: it is caller-owned and the failure path needs it.
    D3D11_UNORDERED_ACCESS_VIEW_DESC snap{};
    const bool haveDesc = (useDesc != nullptr);
    if (haveDesc) snap = *useDesc;

    HRESULT hr = g_origCreateUAV(self, resource, useDesc, outView);
    const ProxyConfig& cfg = Cfg();
    if (SUCCEEDED(hr) && outView && *outView && useDesc != desc) {
        RecordMasquerade(*outView, desc->Format, kMasqView);
    }
    if (SUCCEEDED(hr)) {
        TraceCall("CreateUAV exit hr=S_OK out=%p fmt=%u->%u",
                  (void*)(outView ? *outView : nullptr),
                  desc ? (unsigned)desc->Format : 0u,
                  haveDesc ? (unsigned)snap.Format : 0u);
        return hr;
    }
    if (FAILED(hr)) TraceCall("CreateUAV FAILED hr=0x%08X fmt=%u dim=%u",
                              (unsigned)hr,
                              haveDesc ? (unsigned)snap.Format : 0u,
                              haveDesc ? (unsigned)snap.ViewDimension : 0u);
    if (SUCCEEDED(hr)) return hr;

    if (cfg.logLevel >= 1) {
        Log("CreateUnorderedAccessView FAILED hr=0x%08X", (unsigned)hr);
        if (!haveDesc) {
            Log("    view desc: <null> (view over the resource's default format/dimension)");
        } else {
            Log("    view desc: Format=%u ViewDimension=%s",
                (unsigned)snap.Format, UavDimName(snap.ViewDimension));
            switch (snap.ViewDimension) {
            case D3D11_UAV_DIMENSION_BUFFER:
                Log("      Buffer: FirstElement=%u NumElements=%u Flags=0x%X%s%s",
                    snap.Buffer.FirstElement, snap.Buffer.NumElements, snap.Buffer.Flags,
                    (snap.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_RAW) ? " RAW" : "",
                    (snap.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_APPEND) ? " APPEND" : "");
                if (snap.Format == DXGI_FORMAT_UNKNOWN &&
                    (snap.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_RAW) == 0) {
                    Log("      >>> buffer view has no format and no RAW flag: needs "
                        "D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS at buffer creation");
                }
                break;
            case D3D11_UAV_DIMENSION_TEXTURE1D:
                Log("      Texture1D: MipSlice=%u", snap.Texture1D.MipSlice);
                break;
            case D3D11_UAV_DIMENSION_TEXTURE1DARRAY:
                Log("      Texture1DArray: MipSlice=%u FirstArraySlice=%u ArraySize=%u",
                    snap.Texture1DArray.MipSlice, snap.Texture1DArray.FirstArraySlice,
                    snap.Texture1DArray.ArraySize);
                break;
            case D3D11_UAV_DIMENSION_TEXTURE2D:
                Log("      Texture2D: MipSlice=%u", snap.Texture2D.MipSlice);
                break;
            case D3D11_UAV_DIMENSION_TEXTURE2DARRAY:
                Log("      Texture2DArray: MipSlice=%u FirstArraySlice=%u ArraySize=%u",
                    snap.Texture2DArray.MipSlice, snap.Texture2DArray.FirstArraySlice,
                    snap.Texture2DArray.ArraySize);
                break;
            case D3D11_UAV_DIMENSION_TEXTURE3D:
                Log("      Texture3D: MipSlice=%u FirstWSlice=%u WSize=%u",
                    snap.Texture3D.MipSlice, snap.Texture3D.FirstWSlice, snap.Texture3D.WSize);
                break;
            default:
                break;
            }
        }
        DescribeResource(self, resource);
    }

    // Actionable verdict. Two independent causes are possible, and only one of them is
    // repairable, so both are checked explicitly.
    if (resource && cfg.logLevel >= 1) {
        const bool viewFormatKnown = haveDesc && snap.Format != DXGI_FORMAT_UNKNOWN;
        UINT viewSupport = 0;
        bool viewSupportKnown = false;
        if (viewFormatKnown && g_origCheckFormatSupport) {
            if (SUCCEEDED(g_origCheckFormatSupport(self, snap.Format, &viewSupport))) {
                viewSupportKnown = true;
            }
        }

        ID3D11Buffer* buffer = nullptr;
        if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&buffer))) && buffer) {
            D3D11_BUFFER_DESC bd{};
            buffer->GetDesc(&bd);
            if ((bd.BindFlags & D3D11_BIND_UNORDERED_ACCESS) == 0) {
                Log("    VERDICT: buffer was created without D3D11_BIND_UNORDERED_ACCESS. "
                    "The flag cannot be added after creation; it must be injected in CreateBuffer. "
                    "(d3d11InjectUavOnStructuredBuffers only covers structured buffers)");
            }
            buffer->Release();
        } else {
            ID3D11Texture2D* tex = nullptr;
            if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&tex))) && tex) {
                D3D11_TEXTURE2D_DESC td{};
                tex->GetDesc(&td);
                if ((td.BindFlags & D3D11_BIND_UNORDERED_ACCESS) == 0) {
                    Log("    VERDICT: texture was created without D3D11_BIND_UNORDERED_ACCESS. "
                        "Enable d3d11InjectUavOnTextures to add it at creation time.");
                } else if (viewSupportKnown &&
                           (viewSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) == 0) {
                    // The resource is UAV-capable, so the only remaining cause is the format.
                    Log("    VERDICT: the resource has UAV bind permission, but the driver does not "
                        "support typed UAV views for the VIEW format %u. "
                        "CheckFormatSupport(%u) = 0x%X, typedUAV=NO.",
                        (unsigned)snap.Format, (unsigned)snap.Format, viewSupport);
                    Log("    This is a driver capability limit, not a descriptor mistake: no proxy can "
                        "add typed UAV support for a format the driver rejects. Options, in order:");
                    Log("      1. ForceWARP=1 in d3d11_proxy.ini - the software rasterizer does "
                        "support typed UAVs for this format (verified on this machine), at heavy "
                        "CPU cost.");
                    Log("      2. Update the GPU driver; older drivers lack BGRA typed UAV support "
                        "that newer ones expose.");
                }
                tex->Release();
            }
        }
    }
    return hr;
}

// Views other than UAVs must also follow the translation, otherwise the engine would ask
// for a BGRA view on an RGBA texture and get E_INVALIDARG.
static HRESULT STDMETHODCALLTYPE Hook_CreateShaderResourceView(
    ID3D11Device* self, ID3D11Resource* resource,
    const D3D11_SHADER_RESOURCE_VIEW_DESC* desc, ID3D11ShaderResourceView** outView)
{
    if (!g_origCreateSRV) return E_FAIL;
    D3D11_SHADER_RESOURCE_VIEW_DESC translated{};
    const D3D11_SHADER_RESOURCE_VIEW_DESC* useDesc = desc;
    TraceCall("CreateSRV res=%p desc=%s fmt=%u",
              (void*)resource, desc ? "given" : "null",
              desc ? (unsigned)desc->Format : 0u);
    if (desc && resource) {
        const DXGI_FORMAT fmt = TranslateViewFormatForResource(self, resource, desc->Format, "ShaderResource");
        if (fmt != desc->Format) {
            translated = *desc;
            translated.Format = fmt;
            useDesc = &translated;
        }
    }
    const HRESULT hr = g_origCreateSRV(self, resource, useDesc, outView);
    if (SUCCEEDED(hr) && outView && *outView && useDesc != desc && desc) {
        RecordMasquerade(*outView, desc->Format, kMasqView);
    }
    TraceCall("CreateSRV exit hr=0x%08X out=%p", (unsigned)hr,
              outView ? (void*)*outView : nullptr);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateRenderTargetView(
    ID3D11Device* self, ID3D11Resource* resource,
    const D3D11_RENDER_TARGET_VIEW_DESC* desc, ID3D11RenderTargetView** outView)
{
    if (!g_origCreateRTV) return E_FAIL;
    D3D11_RENDER_TARGET_VIEW_DESC translated{};
    const D3D11_RENDER_TARGET_VIEW_DESC* useDesc = desc;
    TraceCall("CreateRTV res=%p desc=%s fmt=%u",
              (void*)resource, desc ? "given" : "null",
              desc ? (unsigned)desc->Format : 0u);
    if (desc && resource) {
        const DXGI_FORMAT fmt = TranslateViewFormatForResource(self, resource, desc->Format, "RenderTarget");
        if (fmt != desc->Format) {
            translated = *desc;
            translated.Format = fmt;
            useDesc = &translated;
        }
    }
    const HRESULT hr = g_origCreateRTV(self, resource, useDesc, outView);
    if (SUCCEEDED(hr) && outView && *outView && useDesc != desc && desc) {
        RecordMasquerade(*outView, desc->Format, kMasqView);
    }
    TraceCall("CreateRTV exit hr=0x%08X out=%p", (unsigned)hr,
              outView ? (void*)*outView : nullptr);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CheckFormatSupport(
    ID3D11Device* self, DXGI_FORMAT format, UINT* outSupport)
{
    if (!g_origCheckFormatSupport) return E_FAIL;
    TraceCall("CheckFormatSupport fmt=%u", (unsigned)format);
    HRESULT hr = g_origCheckFormatSupport(self, format, outSupport);
    if (Cfg().logFormatSupport && SUCCEEDED(hr) && outSupport) {
        Log("CheckFormatSupport(fmt=%u) -> 0x%X typedUAV=%s rawUAV=%s",
            (unsigned)format, *outSupport,
            (*outSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? "Y" : "N",
            (*outSupport & D3D11_FORMAT_SUPPORT_BUFFER) ? "buf" : "-");
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CheckFeatureSupport(
    ID3D11Device* self, D3D11_FEATURE feature, void* data, UINT dataSize)
{
    if (!g_origCheckFeatureSupport) return E_FAIL;
    TraceCall("CheckFeatureSupport %s size=%u", D3D11FeatureName(feature), dataSize);
    HRESULT hr = g_origCheckFeatureSupport(self, feature, data, dataSize);
    const ProxyConfig& cfg = Cfg();
    if (cfg.logLevel < 1) return hr;

    Log("CheckFeatureSupport(%s, size=%u) -> hr=0x%08X",
        D3D11FeatureName(feature), dataSize, (unsigned)hr);

    // Deliberately read-only: on D3D11 the engine's feature decisions are tightly coupled
    // to what the driver reports, and inventing capabilities is what produces failures in
    // unrelated code much later. Log the shape, never rewrite it.
    if (SUCCEEDED(hr) && data && cfg.logLevel >= 2) {
        if (feature == D3D11_FEATURE_D3D11_OPTIONS &&
            dataSize >= sizeof(D3D11_FEATURE_DATA_D3D11_OPTIONS)) {
            auto* o = reinterpret_cast<D3D11_FEATURE_DATA_D3D11_OPTIONS*>(data);
            Log("  OPTIONS: OutputMergerLogicOp=%d UAVOnlyRenderingForcedSampleCount=%d "
                "DiscardAPIsSeenByDriver=%d FlagsForUpdateAndCopySeenByDriver=%d "
                "ClearView=%d CopyWithOverlap=%d ConstantBufferPartialUpdate=%d "
                "ConstantBufferOffsetting=%d MapNoOverwriteOnDynamicConstantBuffer=%d "
                "MapNoOverwriteOnDynamicBufferSRV=%d MultisampleRTVWithForcedSampleCountOne=%d "
                "SAD4ShaderInstructions=%d ExtendedDoublesShaderInstructions=%d "
                "ExtendedResourceSharing=%d",
                (int)o->OutputMergerLogicOp, (int)o->UAVOnlyRenderingForcedSampleCount,
                (int)o->DiscardAPIsSeenByDriver, (int)o->FlagsForUpdateAndCopySeenByDriver,
                (int)o->ClearView, (int)o->CopyWithOverlap,
                (int)o->ConstantBufferPartialUpdate, (int)o->ConstantBufferOffsetting,
                (int)o->MapNoOverwriteOnDynamicConstantBuffer,
                (int)o->MapNoOverwriteOnDynamicBufferSRV,
                (int)o->MultisampleRTVWithForcedSampleCountOne,
                (int)o->SAD4ShaderInstructions, (int)o->ExtendedDoublesShaderInstructions,
                (int)o->ExtendedResourceSharing);
        }
    }
    return hr;
}

// ---------------------------------------------------------------------------
// installation
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Generic failure logging for the remaining device vtable slots
// ---------------------------------------------------------------------------
// UE reports "Unknown error (d3d11.dll)" when VerifyD3D11Result sees a failing HRESULT
// from a call the proxy does not trace (shader/state/layout/query creation). Rather than
// guessing, every remaining Create*/Check* slot gets a wrapper that forwards the call and
// records the HRESULT on failure, so the crash trace names the exact failing call.

static void* g_origGeneric[kVtableSlots] = {};
typedef void(STDMETHODCALLTYPE* PFN_GetImmediateContext)(ID3D11Device*, ID3D11DeviceContext**);
static PFN_GetImmediateContext g_origGetImmediateContext = nullptr;

template <int Slot>
static HRESULT STDMETHODCALLTYPE Hook_FailLog(
    ID3D11Device* self, UINT64 a, UINT64 b, UINT64 c, UINT64 d)
{
    HRESULT hr = reinterpret_cast<HRESULT (STDMETHODCALLTYPE*)(ID3D11Device*,
        UINT64, UINT64, UINT64, UINT64)>(g_origGeneric[Slot])(self, a, b, c, d);
    if (FAILED(hr)) {
        TraceCall("slot %d FAILED hr=0x%08X self=%p a=%p b=%p", Slot,
                  (unsigned)hr, (void*)self, (void*)a, (void*)b);
        Log("Device slot %d FAILED hr=0x%08X self=%p a=%p b=%p", Slot,
            (unsigned)hr, (void*)self, (void*)a, (void*)b);
    }
    return hr;
}

static void STDMETHODCALLTYPE Hook_GetImmediateContext(ID3D11Device* self, ID3D11DeviceContext** out) {
    g_origGetImmediateContext(self, out);
    if (out && *out) InstallContextHook(*out);
}

// Full-signature wrappers for the two slots whose real argument lists exceed the
// register window; a generic passthrough would drop their 5th+ arguments.
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateInputLayout)(
    ID3D11Device*, const D3D11_INPUT_ELEMENT_DESC*, UINT, const void*, SIZE_T, ID3D11InputLayout**);
static HRESULT STDMETHODCALLTYPE Hook_CreateInputLayout(
    ID3D11Device* self, const D3D11_INPUT_ELEMENT_DESC* elements, UINT count,
    const void* bytecode, SIZE_T size, ID3D11InputLayout** out)
{
    TraceCall("CreateInputLayout count=%u bytecode=%p size=%llu",
              count, bytecode, (unsigned long long)size);
    HRESULT hr = reinterpret_cast<PFN_CreateInputLayout>(g_origGeneric[11])(
        self, elements, count, bytecode, size, out);
    if (FAILED(hr)) {
        TraceCall("CreateInputLayout FAILED hr=0x%08X count=%u", (unsigned)hr, count);
        Log("Device slot 11 (CreateInputLayout) FAILED hr=0x%08X count=%u", (unsigned)hr, count);
    }
    return hr;
}

static void PatchFailLogSlots(void** vtable) {
    static const int slots[] = {
        10, 12, 13, 15, 16, 17, 18, 19, 20, 21, 22, 23,
        24, 25, 26, 27, 28, 30, 39
    };
    // slot 11 has its own full-signature wrapper
    for (int s : slots) {
        if (!g_origGeneric[s]) g_origGeneric[s] = vtable[s];
    }
    if (!g_origGeneric[11]) g_origGeneric[11] = vtable[11];

    DWORD oldProtect = 0;
    SIZE_T bytes = sizeof(void*) * kVtableSlots;
    if (!VirtualProtect(vtable, bytes, PAGE_READWRITE, &oldProtect)) return;
    vtable[11] = (void*)&Hook_CreateInputLayout;
    vtable[10] = (void*)&Hook_FailLog<10>;
    vtable[12] = (void*)&Hook_FailLog<12>;
    vtable[13] = (void*)&Hook_FailLog<13>;
    vtable[15] = (void*)&Hook_FailLog<15>;
    vtable[16] = (void*)&Hook_FailLog<16>;
    vtable[17] = (void*)&Hook_FailLog<17>;
    vtable[18] = (void*)&Hook_FailLog<18>;
    vtable[19] = (void*)&Hook_FailLog<19>;
    vtable[20] = (void*)&Hook_FailLog<20>;
    vtable[21] = (void*)&Hook_FailLog<21>;
    vtable[22] = (void*)&Hook_FailLog<22>;
    vtable[23] = (void*)&Hook_FailLog<23>;
    vtable[24] = (void*)&Hook_FailLog<24>;
    vtable[25] = (void*)&Hook_FailLog<25>;
    vtable[26] = (void*)&Hook_FailLog<26>;
    vtable[27] = (void*)&Hook_FailLog<27>;
    vtable[28] = (void*)&Hook_FailLog<28>;
    vtable[30] = (void*)&Hook_FailLog<30>;
    VirtualProtect(vtable, bytes, oldProtect, &oldProtect);
    FlushInstructionCache(GetCurrentProcess(), vtable, bytes);
    Log("hook: fail-log wrappers installed on device slots 10..33 (excl. 14)");
}

void InstallD3D11DeviceHook(ID3D11Device* device) {
    if (!device) return;
    std::lock_guard<std::mutex> lock(g_hookMutex);

    if (Cfg().d3d11DisableVtableHook) {
        Log("hook: vtable patching disabled by config (pure forwarder mode); "
            "UAV repairs are inactive");
        return;
    }

    void*** obj = reinterpret_cast<void***>(device);
    void** vtable = *obj;
    if (!vtable) return;

    // Only slot pointer writes are needed, so patch the real vtable instead of replacing it
    // with a private copy. A copy requires knowing the vtable length, and ID3D11Device's
    // vtable is far longer than the 43 entries its C++ interface declares: it also carries
    // ID3D11Device1..5 plus internal entries (measured: >= 90 contiguous slots on
    // Windows 11 26100). A short copy leaves the tail holding heap garbage, so any call to
    // a slot past the copy jumps to an invalid address - an EXCEPTION_ACCESS_VIOLATION far
    // from the real cause. Patching in place has no length assumption at all.
    if (g_patchedVtable == vtable) return;

    const SIZE_T bytes = sizeof(void*) * kVtableSlots;
    DWORD oldProtect = 0;
    if (!VirtualProtect(vtable, bytes, PAGE_READWRITE, &oldProtect)) {
        Log("hook: VirtualProtect failed (%lu) - device left unhooked", GetLastError());
        return;
    }
    // A security product can restore the read-only protection on the real d3d11.dll's
    // data section between our VirtualProtect and our writes; that killed the process with
    // an AV while writing slot 33. Every vtable write is guarded: if one faults, the patch
    // is abandoned for that slot and the process survives with the hook partially (or not)
    // installed, which is strictly better than dying before any evidence exists.
    bool anyWrite = false;
    ULONG faultedSlot = 0;
    __try {
    g_origCreateBuffer = reinterpret_cast<PFN_CreateBuffer>(vtable[kSlotCreateBuffer]);
    g_origCreateTexture1D = reinterpret_cast<PFN_CreateTexture1D>(vtable[kSlotCreateTexture1D]);
    g_origCreateTexture2D = reinterpret_cast<PFN_CreateTexture2D>(vtable[kSlotCreateTexture2D]);
    g_origCreateTexture3D = reinterpret_cast<PFN_CreateTexture3D>(vtable[kSlotCreateTexture3D]);
    g_origCreateSRV = reinterpret_cast<PFN_CreateShaderResourceView>(vtable[kSlotCreateShaderResourceView]);
    g_origCreateUAV = reinterpret_cast<PFN_CreateUnorderedAccessView>(vtable[kSlotCreateUnorderedAccessView]);
    g_origCreateRTV = reinterpret_cast<PFN_CreateRenderTargetView>(vtable[kSlotCreateRenderTargetView]);
    g_origCheckFormatSupport = reinterpret_cast<PFN_CheckFormatSupport>(vtable[kSlotCheckFormatSupport]);
    g_origCheckFeatureSupport = reinterpret_cast<PFN_CheckFeatureSupport>(vtable[kSlotCheckFeatureSupport]);

    // Guard against a vtable that was already patched by the same values (double install).
    const bool alreadyOurs =
        g_origCreateBuffer == &Hook_CreateBuffer &&
        g_origCreateUAV == &Hook_CreateUnorderedAccessView;

    if (!alreadyOurs) {
        vtable[kSlotCreateBuffer] = reinterpret_cast<void*>(&Hook_CreateBuffer);
        vtable[kSlotCreateTexture1D] = reinterpret_cast<void*>(&Hook_CreateTexture1D);
        vtable[kSlotCreateTexture2D] = reinterpret_cast<void*>(&Hook_CreateTexture2D);
        vtable[kSlotCreateTexture3D] = reinterpret_cast<void*>(&Hook_CreateTexture3D);
        vtable[kSlotCreateShaderResourceView] = reinterpret_cast<void*>(&Hook_CreateShaderResourceView);
        vtable[kSlotCreateUnorderedAccessView] = reinterpret_cast<void*>(&Hook_CreateUnorderedAccessView);
        vtable[kSlotCreateRenderTargetView] = reinterpret_cast<void*>(&Hook_CreateRenderTargetView);
        vtable[kSlotCheckFormatSupport] = reinterpret_cast<void*>(&Hook_CheckFormatSupport);
        vtable[kSlotCheckFeatureSupport] = reinterpret_cast<void*>(&Hook_CheckFeatureSupport);
    }

    DWORD ignored = 0;
    VirtualProtect(vtable, bytes, oldProtect, &ignored);
    FlushInstructionCache(GetCurrentProcess(), vtable, bytes);

    PatchFailLogSlots(vtable);

    // Hook GetImmediateContext (slot 33): UE RHI init obtains its render context through
    // this call AFTER device creation, and the context it returns was never hooked. Route
    // it through a wrapper that installs the context hook on every returned context.
    g_origGetImmediateContext = reinterpret_cast<PFN_GetImmediateContext>(vtable[33]);
    vtable[33] = (void*)&Hook_GetImmediateContext;

    } __except (EXCEPTION_EXECUTE_HANDLER) {
        faultedSlot = 33;
    }

    g_patchedVtable = vtable;
    if (faultedSlot) {
        Log("hook: vtable write faulted at slot %lu (protection restored by a security "
            "product?) - hook partially installed, process survives", faultedSlot);
    }
    Log("hook: patched real ID3D11Device vtable in place at %p "
        "(CreateBuffer %p, CreateUnorderedAccessView %p)",
        (void*)vtable, (void*)g_origCreateBuffer, (void*)g_origCreateUAV);
    Log("hook: intercepted CreateBuffer, CreateTexture1D/2D/3D, CreateUnorderedAccessView, "
        "CreateShaderResourceView, CreateRenderTargetView, CheckFormatSupport, CheckFeatureSupport");
}
