#include "context_hook.h"
#include "call_trace.h"

#include <d3d11.h>
#include <windows.h>
#include <cstdint>

// ID3D11DeviceContext vtable layout (x64):
//   0..2   IUnknown (QueryInterface, AddRef, Release)
//   3..6   ID3D11DeviceChild (GetDevice, GetPrivateData, SetPrivateData, SetPrivateDataInterface)
//   7..    ID3D11DeviceContext methods, in d3d11.h declaration order.
namespace {

void** g_ctxVtable = nullptr;
enum {
    kVtableCtxSlots = 80,
    kSlotDrawIndexed = 12,
    kSlotDraw = 13,
    kSlotMap = 14,
    kSlotUnmap = 15,
    kSlotDrawIndexedInstanced = 20,
    kSlotDrawInstanced = 21,
    kSlotIASetPrimitiveTopology = 24,
    kSlotOMSetRenderTargets = 32,
    kSlotDispatch = 40,
    kSlotRSSetViewports = 42,
    kSlotClearRTV = 44,
    kSlotFlush = 67,
    kSlotUpdateSubresource = 72,
};
void* g_orig[kVtableCtxSlots] = {};

// --- wrappers --------------------------------------------------------------

void STDMETHODCALLTYPE Hook_DrawIndexed(ID3D11DeviceContext* self, UINT count, UINT start, INT base) {
    TraceCall("DrawIndexed count=%u start=%u base=%d", count, start, base);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT)>(
        g_orig[kSlotDrawIndexed])(self, count, start, base);
}

void STDMETHODCALLTYPE Hook_Draw(ID3D11DeviceContext* self, UINT count, UINT start) {
    TraceCall("Draw count=%u start=%u", count, start);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT)>(
        g_orig[kSlotDraw])(self, count, start);
}

HRESULT STDMETHODCALLTYPE Hook_Map(ID3D11DeviceContext* self, ID3D11Resource* res, UINT sub,
                                   D3D11_MAP type, UINT flags, UINT lockFlags,
                                   D3D11_MAPPED_SUBRESOURCE* out) {
    TraceCall("Map res=%p type=%u flags=0x%X", (void*)res, (unsigned)type, flags);
    HRESULT hr = reinterpret_cast<HRESULT (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*,
        UINT, D3D11_MAP, UINT, UINT, D3D11_MAPPED_SUBRESOURCE*)>(g_orig[kSlotMap])(
        self, res, sub, type, flags, lockFlags, out);
    if (FAILED(hr)) TraceCall("Map FAILED hr=0x%08X", (unsigned)hr);
    return hr;
}

void STDMETHODCALLTYPE Hook_Unmap(ID3D11DeviceContext* self, ID3D11Resource* res, UINT sub) {
    TraceCall("Unmap res=%p", (void*)res);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT)>(
        g_orig[kSlotUnmap])(self, res, sub);
}

void STDMETHODCALLTYPE Hook_DrawIndexedInstanced(ID3D11DeviceContext* self, UINT indexCount,
    UINT instanceCount, UINT start, INT base, UINT startInstance) {
    TraceCall("DrawIndexedInstanced ic=%u inst=%u start=%u base=%d", indexCount, instanceCount, start, base);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT)>(
        g_orig[kSlotDrawIndexedInstanced])(self, indexCount, instanceCount, start, base, startInstance);
}

void STDMETHODCALLTYPE Hook_DrawInstanced(ID3D11DeviceContext* self, UINT vertexCount,
    UINT instanceCount, UINT startVertex, UINT startInstance) {
    TraceCall("DrawInstanced vc=%u inst=%u start=%u", vertexCount, instanceCount, startVertex);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT)>(
        g_orig[kSlotDrawInstanced])(self, vertexCount, instanceCount, startVertex, startInstance);
}

void STDMETHODCALLTYPE Hook_IASetPrimitiveTopology(ID3D11DeviceContext* self, D3D11_PRIMITIVE_TOPOLOGY t) {
    TraceCall("IASetPrimitiveTopology %u", (unsigned)t);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, D3D11_PRIMITIVE_TOPOLOGY)>(
        g_orig[kSlotIASetPrimitiveTopology])(self, t);
}

void STDMETHODCALLTYPE Hook_OMSetRenderTargets(ID3D11DeviceContext* self, UINT n,
    ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv) {
    TraceCall("OMSetRenderTargets n=%u dsv=%p", n, (void*)dsv);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT,
        ID3D11RenderTargetView* const*, ID3D11DepthStencilView*)>(
        g_orig[kSlotOMSetRenderTargets])(self, n, rtvs, dsv);
}

void STDMETHODCALLTYPE Hook_Dispatch(ID3D11DeviceContext* self, UINT x, UINT y, UINT z) {
    TraceCall("Dispatch %u %u %u", x, y, z);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT)>(
        g_orig[kSlotDispatch])(self, x, y, z);
}

void STDMETHODCALLTYPE Hook_RSSetViewports(ID3D11DeviceContext* self, UINT n, const D3D11_VIEWPORT* vps) {
    if (vps && n) TraceCall("RSSetViewports %ux%u @%.0f,%.0f", (unsigned)vps[0].Width,
        (unsigned)vps[0].Height, vps[0].TopLeftX, vps[0].TopLeftY);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*)>(
        g_orig[kSlotRSSetViewports])(self, n, vps);
}

void STDMETHODCALLTYPE Hook_ClearRenderTargetView(ID3D11DeviceContext* self,
    ID3D11RenderTargetView* rtv, const FLOAT color[4]) {
    TraceCall("ClearRenderTargetView rtv=%p", (void*)rtv);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT*)>(
        g_orig[kSlotClearRTV])(self, rtv, color);
}

void STDMETHODCALLTYPE Hook_Flush(ID3D11DeviceContext* self) {
    TraceCall("Flush");
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*)>(g_orig[kSlotFlush])(self);
}

void STDMETHODCALLTYPE Hook_UpdateSubresource(ID3D11DeviceContext* self, ID3D11Resource* res,
    UINT sub, const D3D11_BOX* box, const void* data, UINT rowPitch, UINT depthPitch) {
    TraceCall("UpdateSubresource res=%p sub=%u data=%p row=%u", (void*)res, sub, data, rowPitch);
    reinterpret_cast<void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT,
        const D3D11_BOX*, const void*, UINT, UINT)>(g_orig[kSlotUpdateSubresource])(
        self, res, sub, box, data, rowPitch, depthPitch);
}

}  // namespace

void InstallContextHook(ID3D11DeviceContext* context) {
    if (!context || g_ctxVtable) return;
    void** vtable = *reinterpret_cast<void***>(context);
    if (!vtable) return;

    // Only hook a vtable that lives inside a module image (the real d3d11.dll's data
    // section). Some engines wrap ID3D11Device in their own object with a small heap-
    // allocated vtable; writing our 80-slot assumption into such a vtable corrupts the
    // wrapper's function pointers and crashes the process on the next call (observed:
    // CheckFeatureSupport reading 0xE after hooking a heap vtable at 0x2BB13500).
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(vtable), &owner) || !owner) {
        TraceCall("context hook SKIPPED: vtable %p is on the heap (wrapped device)", (void*)vtable);
        return;
    }
    wchar_t name[MAX_PATH] = {};
    GetModuleFileNameW(owner, name, MAX_PATH);
    TraceCall("context hook: vtable %p owner=%ls", (void*)vtable, name);

    g_ctxVtable = vtable;
    g_orig[kSlotDrawIndexed] = vtable[kSlotDrawIndexed];
    g_orig[kSlotDraw] = vtable[kSlotDraw];
    g_orig[kSlotMap] = vtable[kSlotMap];
    g_orig[kSlotUnmap] = vtable[kSlotUnmap];
    g_orig[kSlotDrawIndexedInstanced] = vtable[kSlotDrawIndexedInstanced];
    g_orig[kSlotDrawInstanced] = vtable[kSlotDrawInstanced];
    g_orig[kSlotIASetPrimitiveTopology] = vtable[kSlotIASetPrimitiveTopology];
    g_orig[kSlotOMSetRenderTargets] = vtable[kSlotOMSetRenderTargets];
    g_orig[kSlotDispatch] = vtable[kSlotDispatch];
    g_orig[kSlotRSSetViewports] = vtable[kSlotRSSetViewports];
    g_orig[kSlotClearRTV] = vtable[kSlotClearRTV];
    g_orig[kSlotFlush] = vtable[kSlotFlush];
    g_orig[kSlotUpdateSubresource] = vtable[kSlotUpdateSubresource];

    DWORD oldProtect = 0;
    SIZE_T bytes = sizeof(void*) * kVtableCtxSlots;
    if (!VirtualProtect(vtable, bytes, PAGE_READWRITE, &oldProtect)) return;
    vtable[kSlotDrawIndexed] = (void*)&Hook_DrawIndexed;
    vtable[kSlotDraw] = (void*)&Hook_Draw;
    vtable[kSlotMap] = (void*)&Hook_Map;
    vtable[kSlotUnmap] = (void*)&Hook_Unmap;
    vtable[kSlotDrawIndexedInstanced] = (void*)&Hook_DrawIndexedInstanced;
    vtable[kSlotDrawInstanced] = (void*)&Hook_DrawInstanced;
    vtable[kSlotIASetPrimitiveTopology] = (void*)&Hook_IASetPrimitiveTopology;
    vtable[kSlotOMSetRenderTargets] = (void*)&Hook_OMSetRenderTargets;
    vtable[kSlotDispatch] = (void*)&Hook_Dispatch;
    vtable[kSlotRSSetViewports] = (void*)&Hook_RSSetViewports;
    vtable[kSlotClearRTV] = (void*)&Hook_ClearRenderTargetView;
    vtable[kSlotFlush] = (void*)&Hook_Flush;
    vtable[kSlotUpdateSubresource] = (void*)&Hook_UpdateSubresource;
    VirtualProtect(vtable, bytes, oldProtect, &oldProtect);
    FlushInstructionCache(GetCurrentProcess(), vtable, bytes);
    TraceCall("context hook installed vtable=%p", (void*)vtable);
}
