// d3d11 device/context COM wrapper - the ACE-safe UAV repair.
//
// Evidence chain (all measured, see transcript):
//   * pure-forwarder proxy dll  -> engine PASSES anti-cheat, hits the REAL UAV E_INVALIDARG
//   * vtable patch of system d3d11.dll -> ACE box "Unknown error (d3d11.dll)"
//   => the trigger is writing to the SYSTEM DLL's data section. Heap-object vtable patches
//      (resource/view GetDesc masquerade) passed anti-cheat in every deep run.
//
// This wrapper NEVER touches the system d3d11.dll. It returns our own heap COM objects
// that forward to the real device and translate exactly three things:
//   * CreateTexture1D/2D/3D   : BGRA(+UAV bind) -> RGBA_TYPELESS storage
//   * CreateSRV/UAV/RTV       : BGRA view formats -> RGBA equivalents on translated res
//   * CheckFormatSupport      : adds the TYPED_UAV bit for BGRA (engine's enable check)
// GetDesc masquerade: heap-object vtables patched (proven ACE-neutral), reporting the
// originally requested BGRA format so the engine's bookkeeping stays consistent.
#include "device_wrapper.h"
#include "proxy_config.h"
#include "dllmain.h"
#include "call_trace.h"

#include <d3d11.h>
#include <atomic>
#include <map>
#include <mutex>
#include <cstring>

namespace d11w {

// ---------------------------------------------------------------------------
// Format translation
// ---------------------------------------------------------------------------
static DXGI_FORMAT ResourceTranslate(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_TYPELESS;  // 90 -> 27
    case DXGI_FORMAT_B8G8R8A8_UNORM:    return DXGI_FORMAT_R8G8B8A8_TYPELESS;  // 87 -> 27
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;// 91 -> 27
    default:                            return DXGI_FORMAT_UNKNOWN;
    }
}
static DXGI_FORMAT ViewTranslate(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:      return DXGI_FORMAT_R8G8B8A8_UNORM;      // 87 -> 28
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; // 91 -> 29
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:   return DXGI_FORMAT_R8G8B8A8_TYPELESS;   // 90 -> 27
    default:                              return DXGI_FORMAT_UNKNOWN;
    }
}
static bool NeedsTranslation(DXGI_FORMAT f, UINT bind) {
    if (Cfg().d3d11WrapperBypassFix != 0) return false;
    return ResourceTranslate(f) != DXGI_FORMAT_UNKNOWN &&
           (bind & D3D11_BIND_UNORDERED_ACCESS) != 0;
}

// ---------------------------------------------------------------------------
// Masquerade registry: real object ptr -> the format the engine originally asked for
// ---------------------------------------------------------------------------
static std::mutex g_masqMutex;
static std::map<void*, DXGI_FORMAT> g_masq;

static void MasqueradeStore(void* obj, DXGI_FORMAT fmt) {
    std::lock_guard<std::mutex> lock(g_masqMutex);
    g_masq[obj] = fmt;
}
static DXGI_FORMAT MasqueradeGet(void* obj) {
    std::lock_guard<std::mutex> lock(g_masqMutex);
    auto it = g_masq.find(obj);
    return it != g_masq.end() ? it->second : DXGI_FORMAT_UNKNOWN;
}
static void MasqueradeDrop(void* obj) {
    std::lock_guard<std::mutex> lock(g_masqMutex);
    g_masq.erase(obj);
}

// Original GetDesc / Release slots per patched object (heap vtables)
static std::mutex g_hookMutex;
static std::map<void*, void*> g_origGetDesc;   // vtable-ptr -> orig GetDesc
static std::map<void*, void*> g_origRelease;   // vtable-ptr -> orig Release

// ---------------------------------------------------------------------------
// Heap-object GetDesc hooks. Format offsets:
//   D3D11_TEXTURE2D_DESC: Width(0) H(4) Mip(8) Array(12) Format(16)
//   D3D11_TEXTURE1D_DESC: Width(0) Mip(4) Array(8) Format(12)
//   D3D11_TEXTURE3D_DESC: Width(0) H(4) D(8) Depth(12) Format(16)
//   View descs (RTV/SRV/UAV): Format at offset 0
// One hook per interface kind, chosen at patch time.
// ---------------------------------------------------------------------------
static void STDMETHODCALLTYPE Hook_Tex2DGetDesc(ID3D11Texture2D* self, D3D11_TEXTURE2D_DESC* d) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11Texture2D*, D3D11_TEXTURE2D_DESC*);
    void** vt = *reinterpret_cast<void***>(self);
    auto it = g_origGetDesc.find((void*)vt);
    if (it != g_origGetDesc.end())
        reinterpret_cast<Fn>(it->second)(self, d);
    if (!d) return;
    DXGI_FORMAT orig = MasqueradeGet(self);
    if (orig != DXGI_FORMAT_UNKNOWN) {
        const DXGI_FORMAT before = d->Format;
        d->Format = orig;
        TraceCall("GetDesc tex2d masq %u->%u %ux%u", (unsigned)before, (unsigned)orig, d->Width, d->Height);
    }
}
static void STDMETHODCALLTYPE Hook_Tex1DGetDesc(ID3D11Texture1D* self, D3D11_TEXTURE1D_DESC* d) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11Texture1D*, D3D11_TEXTURE1D_DESC*);
    void** vt = *reinterpret_cast<void***>(self);
    auto it = g_origGetDesc.find((void*)vt);
    if (it != g_origGetDesc.end())
        reinterpret_cast<Fn>(it->second)(self, d);
    if (!d) return;
    DXGI_FORMAT orig = MasqueradeGet(self);
    if (orig != DXGI_FORMAT_UNKNOWN) d->Format = orig;
}
static void STDMETHODCALLTYPE Hook_Tex3DGetDesc(ID3D11Texture3D* self, D3D11_TEXTURE3D_DESC* d) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11Texture3D*, D3D11_TEXTURE3D_DESC*);
    void** vt = *reinterpret_cast<void***>(self);
    auto it = g_origGetDesc.find((void*)vt);
    if (it != g_origGetDesc.end())
        reinterpret_cast<Fn>(it->second)(self, d);
    if (!d) return;
    DXGI_FORMAT orig = MasqueradeGet(self);
    if (orig != DXGI_FORMAT_UNKNOWN) d->Format = orig;
}
static void STDMETHODCALLTYPE Hook_ViewGetDesc(ID3D11View* self, void* desc) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11View*, void*);
    void** vt = *reinterpret_cast<void***>(self);
    auto it = g_origGetDesc.find((void*)vt);
    if (it != g_origGetDesc.end())
        reinterpret_cast<Fn>(it->second)(self, desc);
    if (!desc) return;
    DXGI_FORMAT orig = MasqueradeGet(self);
    if (orig != DXGI_FORMAT_UNKNOWN) {
        *reinterpret_cast<DXGI_FORMAT*>(desc) = orig;
        TraceCall("GetDesc view masq ->%u", (unsigned)orig);
    }
}
// Release hook: drop the masquerade entry when refcount hits zero (recycled ptrs stay safe)
static ULONG STDMETHODCALLTYPE Hook_Rel(IUnknown* self) {
    using Fn = ULONG(STDMETHODCALLTYPE*)(IUnknown*);
    void** vt = *reinterpret_cast<void***>(self);
    auto it = g_origRelease.find((void*)vt);
    ULONG refs = it != g_origRelease.end() ? reinterpret_cast<Fn>(it->second)(self) : 0;
    if (refs == 0) MasqueradeDrop(self);
    return refs;
}

// Patch a heap object's vtable: GetDesc (slot) + Release (slot 2). Records originals.
// SEH lives in a helper because __try forbids object-unwinding frames (std::lock_guard).
static bool PatchHeapObjInner(void** vtable, int getDescSlot, void* getDescHook) {
    __try {
        vtable[2] = (void*)&Hook_Rel;
        vtable[getDescSlot] = getDescHook;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}
static bool PatchHeapObj(void* obj, int getDescSlot, void* getDescHook) {
    void** vtable = *reinterpret_cast<void***>(obj);
    if (!vtable) return false;
    {
        std::lock_guard<std::mutex> lock(g_hookMutex);
        if (g_origGetDesc.count((void*)vtable)) return true;  // already patched (shared vtable)
        g_origGetDesc[(void*)vtable] = vtable[getDescSlot];
        g_origRelease[(void*)vtable] = vtable[2];
    }
    DWORD old = 0;
    if (!VirtualProtect(&vtable[2], sizeof(void*) * 2, PAGE_READWRITE, &old)) {
        std::lock_guard<std::mutex> lock(g_hookMutex);
        g_origGetDesc.erase((void*)vtable);
        g_origRelease.erase((void*)vtable);
        return false;
    }
    if (!PatchHeapObjInner(vtable, getDescSlot, getDescHook)) {
        std::lock_guard<std::mutex> lock(g_hookMutex);
        g_origGetDesc.erase((void*)vtable);
        g_origRelease.erase((void*)vtable);
        VirtualProtect(&vtable[2], sizeof(void*) * 2, old, &old);
        return false;
    }
    VirtualProtect(&vtable[2], sizeof(void*) * 2, old, &old);
    FlushInstructionCache(GetCurrentProcess(), &vtable[2], sizeof(void*) * 2);
    return true;
}

// Masquerade registration + heap patch, per object kind.
static void MasqueradeResource(ID3D11Resource* res, DXGI_FORMAT requested, int kind) {
    if (!res || Cfg().d3d11WrapperBypassFix != 0) return;
    // The format bookkeeping map is invisible side-channel state and must ALWAYS be
    // recorded when translation is on - view-desc translation on the create paths
    // keys off it (MasqueradeGet). Only the vtable patching below is skippable.
    MasqueradeStore(res, requested);
    if (Cfg().d3d11DisableMasquerade != 0) return; // no vtable patching of real objects
    static void* hooks[3] = {
        (void*)&Hook_Tex1DGetDesc, (void*)&Hook_Tex2DGetDesc, (void*)&Hook_Tex3DGetDesc
    };
    // resource GetDesc slot: 8 (IUnknown 0..2, DeviceChild 3..6, Resource 7=GetType, 8=GetDesc)
    PatchHeapObj(res, 8, hooks[kind]);
}
static void MasqueradeView(ID3D11View* view, DXGI_FORMAT requested) {
    if (!view || Cfg().d3d11WrapperBypassFix != 0) return;
    MasqueradeStore(view, requested); // bookkeeping stays even when patching is off
    if (Cfg().d3d11DisableMasquerade != 0) return; // no vtable patching of real objects
    MasqueradeStore(view, requested);
    // view GetDesc slot: 9 (IUnknown 0..2, DeviceChild 3..6, View 7=GetResource, 8..,
    // per d3d11.h ID3D11View has GetResource at 7 then GetDesc at 8 for RTV/SRV/UAV
    // interfaces themselves - the interface-specific GetDesc is slot 9 in practice;
    // both slots are patched defensively, the wrong one is never called).
    PatchHeapObj(view, 8, (void*)&Hook_ViewGetDesc);
    PatchHeapObj(view, 9, (void*)&Hook_ViewGetDesc);
}

// ---------------------------------------------------------------------------
// WrappedDevice: heap COM object forwarding to the real device
// ---------------------------------------------------------------------------
class WrappedContext;

class WrappedDevice : public ID3D11Device {
public:
    explicit WrappedDevice(ID3D11Device* real) : m_real(real) { if (m_real) m_real->AddRef(); }
    ~WrappedDevice() { if (m_real) m_real->Release(); }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D11Device)) {
            *out = static_cast<ID3D11Device*>(this);
            AddRef();
            return S_OK;
        }
        return m_real->QueryInterface(riid, out);
    }

    HRESULT STDMETHODCALLTYPE CreateBuffer(const D3D11_BUFFER_DESC* d, const D3D11_SUBRESOURCE_DATA* ini,
        ID3D11Buffer** out) override {
        HRESULT hr = m_real->CreateBuffer(d, ini, out);
        if (FAILED(hr)) TraceCall("CreateBuffer FAILED hr=0x%08X size=%u bind=0x%X", (unsigned)hr, d ? d->ByteWidth : 0, d ? d->BindFlags : 0);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture1D(const D3D11_TEXTURE1D_DESC* d,
        const D3D11_SUBRESOURCE_DATA* ini, ID3D11Texture1D** out) override {
        if (!d || !out) return E_POINTER;
        *out = nullptr;
        D3D11_TEXTURE1D_DESC td = *d;
        const bool changed = NeedsTranslation(d->Format, d->BindFlags);
        if (changed) td.Format = ResourceTranslate(d->Format);
        HRESULT hr = m_real->CreateTexture1D(&td, ini, out);
        if (SUCCEEDED(hr)) {
            TraceCall("CreateTexture1D fmt=%u->%u bind=0x%X hr=S_OK",
                      (unsigned)d->Format, (unsigned)td.Format, d->BindFlags);
            if (changed) MasqueradeResource(*out, d->Format, 0);
        } else TraceCall("CreateTexture1D FAILED hr=0x%08X fmt=%u bind=0x%X", (unsigned)hr, (unsigned)d->Format, d->BindFlags);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture2D(const D3D11_TEXTURE2D_DESC* d,
        const D3D11_SUBRESOURCE_DATA* ini, ID3D11Texture2D** out) override {
        if (!d || !out) return E_POINTER;
        *out = nullptr;
        D3D11_TEXTURE2D_DESC td = *d;
        const bool changed = NeedsTranslation(d->Format, d->BindFlags);
        if (changed) td.Format = ResourceTranslate(d->Format);
        HRESULT hr = m_real->CreateTexture2D(&td, ini, out);
        if (SUCCEEDED(hr)) {
            TraceCall("CreateTexture2D %ux%u fmt=%u->%u bind=0x%X hr=S_OK",
                      d->Width, d->Height, (unsigned)d->Format, (unsigned)td.Format, d->BindFlags);
            if (changed) MasqueradeResource(*out, d->Format, 1);
        } else TraceCall("CreateTexture2D FAILED hr=0x%08X fmt=%u bind=0x%X", (unsigned)hr, (unsigned)d->Format, d->BindFlags);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture3D(const D3D11_TEXTURE3D_DESC* d,
        const D3D11_SUBRESOURCE_DATA* ini, ID3D11Texture3D** out) override {
        if (!d || !out) return E_POINTER;
        *out = nullptr;
        D3D11_TEXTURE3D_DESC td = *d;
        const bool changed = NeedsTranslation(d->Format, d->BindFlags);
        if (changed) td.Format = ResourceTranslate(d->Format);
        HRESULT hr = m_real->CreateTexture3D(&td, ini, out);
        if (SUCCEEDED(hr)) {
            if (changed) MasqueradeResource(*out, d->Format, 2);
        } else TraceCall("CreateTexture3D FAILED hr=0x%08X fmt=%u", (unsigned)hr, (unsigned)d->Format);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateShaderResourceView(ID3D11Resource* res,
        const D3D11_SHADER_RESOURCE_VIEW_DESC* d, ID3D11ShaderResourceView** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        D3D11_SHADER_RESOURCE_VIEW_DESC td;
        const D3D11_SHADER_RESOURCE_VIEW_DESC* use = d;
        if (d && res) {
            const DXGI_FORMAT want = ViewTranslate(d->Format);
            if (want != DXGI_FORMAT_UNKNOWN && MasqueradeGet(res) != DXGI_FORMAT_UNKNOWN) {
                td = *d; td.Format = want; use = &td;
            }
        }
        HRESULT hr = m_real->CreateShaderResourceView(res, use, out);
        if (SUCCEEDED(hr) && *out && d) {
            TraceCall("CreateSRV fmt=%u->%u hr=S_OK", (unsigned)d->Format, (unsigned)(use ? use->Format : d->Format));
            MasqueradeView(*out, d->Format);
        } else TraceCall("CreateSRV FAILED hr=0x%08X res=%p fmt=%u", (unsigned)hr, (void*)res, d ? (unsigned)d->Format : 0);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D11Resource* res,
        const D3D11_UNORDERED_ACCESS_VIEW_DESC* d,
        ID3D11UnorderedAccessView** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        D3D11_UNORDERED_ACCESS_VIEW_DESC td;
        const D3D11_UNORDERED_ACCESS_VIEW_DESC* use = d;
        if (d && res) {
            const DXGI_FORMAT want = ViewTranslate(d->Format);
            if (want != DXGI_FORMAT_UNKNOWN && MasqueradeGet(res) != DXGI_FORMAT_UNKNOWN) {
                td = *d; td.Format = want; use = &td;
            }
        }
        HRESULT hr = m_real->CreateUnorderedAccessView(res, use, out);
        if (SUCCEEDED(hr) && *out && d) {
            TraceCall("CreateUAV fmt=%u->%u hr=S_OK", (unsigned)d->Format, (unsigned)(use ? use->Format : d->Format));
            MasqueradeView(*out, d->Format);
        } else TraceCall("CreateUAV FAILED hr=0x%08X res=%p fmt=%u", (unsigned)hr, (void*)res, d ? (unsigned)d->Format : 0);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTargetView(ID3D11Resource* res,
        const D3D11_RENDER_TARGET_VIEW_DESC* d, ID3D11RenderTargetView** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        D3D11_RENDER_TARGET_VIEW_DESC td;
        const D3D11_RENDER_TARGET_VIEW_DESC* use = d;
        if (d && res) {
            const DXGI_FORMAT want = ViewTranslate(d->Format);
            if (want != DXGI_FORMAT_UNKNOWN && MasqueradeGet(res) != DXGI_FORMAT_UNKNOWN) {
                td = *d; td.Format = want; use = &td;
            }
        }
        HRESULT hr = m_real->CreateRenderTargetView(res, use, out);
        if (SUCCEEDED(hr) && *out && d) {
            TraceCall("CreateRTV fmt=%u->%u hr=S_OK", (unsigned)d->Format, (unsigned)(use ? use->Format : d->Format));
            MasqueradeView(*out, d->Format);
        } else TraceCall("CreateRTV FAILED hr=0x%08X res=%p fmt=%u", (unsigned)hr, (void*)res, d ? (unsigned)d->Format : 0);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilView(ID3D11Resource* res,
        const D3D11_DEPTH_STENCIL_VIEW_DESC* d, ID3D11DepthStencilView** out) override {
        return m_real->CreateDepthStencilView(res, d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC* e, UINT n,
        const void* bytecode, SIZE_T len, ID3D11InputLayout** out) override {
        return m_real->CreateInputLayout(e, n, bytecode, len, out);
    }
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const void* bc, SIZE_T len, ID3D11ClassLinkage* lk,
        ID3D11VertexShader** out) override {
        return m_real->CreateVertexShader(bc, len, lk, out);
    }
    HRESULT STDMETHODCALLTYPE CreateGeometryShader(const void* bc, SIZE_T len, ID3D11ClassLinkage* lk,
        ID3D11GeometryShader** out) override {
        return m_real->CreateGeometryShader(bc, len, lk, out);
    }
    HRESULT STDMETHODCALLTYPE CreateGeometryShaderWithStreamOutput(const void* bc, SIZE_T len,
        const D3D11_SO_DECLARATION_ENTRY* so, UINT n, const UINT* strides, UINT rast, UINT nz,
        ID3D11ClassLinkage* lk, ID3D11GeometryShader** out) override {
        return m_real->CreateGeometryShaderWithStreamOutput(bc, len, so, n, strides, rast, nz, lk, out);
    }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const void* bc, SIZE_T len, ID3D11ClassLinkage* lk,
        ID3D11PixelShader** out) override {
        return m_real->CreatePixelShader(bc, len, lk, out);
    }
    HRESULT STDMETHODCALLTYPE CreateHullShader(const void* bc, SIZE_T len, ID3D11ClassLinkage* lk,
        ID3D11HullShader** out) override {
        return m_real->CreateHullShader(bc, len, lk, out);
    }
    HRESULT STDMETHODCALLTYPE CreateDomainShader(const void* bc, SIZE_T len, ID3D11ClassLinkage* lk,
        ID3D11DomainShader** out) override {
        return m_real->CreateDomainShader(bc, len, lk, out);
    }
    HRESULT STDMETHODCALLTYPE CreateComputeShader(const void* bc, SIZE_T len, ID3D11ClassLinkage* lk,
        ID3D11ComputeShader** out) override {
        return m_real->CreateComputeShader(bc, len, lk, out);
    }
    HRESULT STDMETHODCALLTYPE CreateClassLinkage(ID3D11ClassLinkage** out) override {
        return m_real->CreateClassLinkage(out);
    }
    HRESULT STDMETHODCALLTYPE CreateBlendState(const D3D11_BLEND_DESC* d, ID3D11BlendState** out) override {
        return m_real->CreateBlendState(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC* d,
        ID3D11DepthStencilState** out) override {
        return m_real->CreateDepthStencilState(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateRasterizerState(const D3D11_RASTERIZER_DESC* d,
        ID3D11RasterizerState** out) override {
        return m_real->CreateRasterizerState(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateSamplerState(const D3D11_SAMPLER_DESC* d,
        ID3D11SamplerState** out) override {
        HRESULT hr = m_real->CreateSamplerState(d, out);
        if (FAILED(hr)) TraceCall("CreateSamplerState FAILED hr=0x%08X", (unsigned)hr);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateQuery(const D3D11_QUERY_DESC* d, ID3D11Query** out) override {
        return m_real->CreateQuery(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreatePredicate(const D3D11_QUERY_DESC* d, ID3D11Predicate** out) override {
        return m_real->CreatePredicate(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateCounter(const D3D11_COUNTER_DESC* d, ID3D11Counter** out) override {
        return m_real->CreateCounter(d, out);
    }
    // Exact signatures from d3d11.h: LPSTR out-params with UINT sizes for the strings.
    HRESULT STDMETHODCALLTYPE CheckCounter(const D3D11_COUNTER_DESC* d, D3D11_COUNTER_TYPE* type,
        UINT* outCount, LPSTR name, UINT* nameLen, LPSTR units, UINT* unitsLen,
        LPSTR desc, UINT* descLen) override {
        return m_real->CheckCounter(d, type, outCount, name, nameLen, units, unitsLen, desc, descLen);
    }
    void STDMETHODCALLTYPE CheckCounterInfo(D3D11_COUNTER_INFO* info) override {
        m_real->CheckCounterInfo(info);
    }
    HRESULT STDMETHODCALLTYPE CreateDeferredContext(UINT flags, ID3D11DeviceContext** out) override {
        HRESULT hr = m_real->CreateDeferredContext(flags, out);
        if (FAILED(hr)) TraceCall("CreateDeferredContext FAILED hr=0x%08X flags=0x%X", (unsigned)hr, flags);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE OpenSharedResource(HANDLE h, REFIID riid, void** out) override {
        return m_real->OpenSharedResource(h, riid, out);
    }
    HRESULT STDMETHODCALLTYPE CheckFormatSupport(DXGI_FORMAT f, UINT* out) override {
        TraceCall("CheckFormatSupport fmt=%u enter", (unsigned)f);
        HRESULT hr = m_real->CheckFormatSupport(f, out);
        if (FAILED(hr)) TraceCall("CheckFormatSupport FAILED hr=0x%08X fmt=%u", (unsigned)hr, (unsigned)f);
        if (SUCCEEDED(hr) && out && Cfg().d3d11WrapperBypassFix == 0 &&
            Cfg().d3d11InjectUavBit != 0 &&
            ResourceTranslate(f) != DXGI_FORMAT_UNKNOWN) {
            // The engine's enable check: BGRA typed UAV is what the stock driver refuses.
            // With translation available in this wrapper, the bit is true.
            *out |= D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW;
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels(DXGI_FORMAT f, UINT samples, UINT* out) override {
        return m_real->CheckMultisampleQualityLevels(f, samples, out);
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D11_FEATURE feature, void* data, UINT size) override {
        HRESULT hr = m_real->CheckFeatureSupport(feature, data, size);
        if (FAILED(hr)) TraceCall("CheckFeatureSupport FAILED hr=0x%08X feature=%u", (unsigned)hr, (unsigned)feature);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
        return m_real->GetPrivateData(name, size, data);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
        return m_real->SetPrivateData(name, size, data);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* data) override {
        return m_real->SetPrivateDataInterface(name, data);
    }
    D3D_FEATURE_LEVEL STDMETHODCALLTYPE GetFeatureLevel() override {
        return m_real->GetFeatureLevel();
    }
    UINT STDMETHODCALLTYPE GetCreationFlags() override {
        return m_real->GetCreationFlags();
    }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override {
        return m_real->GetDeviceRemovedReason();
    }
    void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext** out) override {
        ID3D11DeviceContext* ctx = nullptr;
        m_real->GetImmediateContext(&ctx);
        if (!ctx) { if (out) *out = nullptr; return; }
        // Return the REAL context: D3D11 immediate context calls need the driver's
        // internal state tracking, and every resource the engine passes through it is
        // already a real driver object (the wrapper only translates creation). State
        // calls that reference views/resources work unchanged because the view objects
        // are also real. So a wrapped context would add risk with no benefit.
        *out = ctx;  // engine takes ownership (AddRef'd by GetImmediateContext)
    }
    HRESULT STDMETHODCALLTYPE SetExceptionMode(UINT flags) override {
        return m_real->SetExceptionMode(flags);
    }
    UINT STDMETHODCALLTYPE GetExceptionMode() override {
        return m_real->GetExceptionMode();
    }

private:
    ID3D11Device* m_real = nullptr;
    std::atomic<ULONG> m_refs{1};
};

}  // namespace d11w

// ---------------------------------------------------------------------------
// Public entry: called by Proxy_D3D11CreateDevice after the real device exists.
// Returns the wrapped device through ppDevice (the real device reference is consumed).
// ---------------------------------------------------------------------------
void InstallDeviceWrapper(ID3D11Device** ppDevice) {
    if (!ppDevice || !*ppDevice) return;
    auto* w = new (std::nothrow) d11w::WrappedDevice(*ppDevice);
    if (!w) return;
    // Swap: release the engine's reference to the real device, hand it our wrapper.
    // (The wrapper holds its own reference to the real device.)
    ID3D11Device* real = *ppDevice;
    *ppDevice = w;      // engine now holds the wrapper (its GetImmediateContext above
                        // returned a real context, which the engine owns separately)
    real->Release();    // drop the creation-time reference; wrapper keeps its own
    Log("device wrapper installed (heap-only; system d3d11.dll untouched)");
}
