// D3D12 -> D3D11 translation wrapper (modules 1+2, single translation unit).
//
// Compiler-driven COM: derives from the real d3d12.h interfaces (vendored DirectX-Headers),
// so a missed or mistyped method fails the build (C2259/C3668 names it) and the ABI cannot
// silently drift. Untranslatable paths return E_NOTIMPL; unknown capability queries return
// zeroed S_OK ("không map được thì cho rỗng").
//
// Architecture:
//   * WrappedDevice: capability reporting + resource creation onto a real D3D11 device
//   * WrappedResource: ID3D12Resource over ID3D11Resource (Map/Unmap forwarded)
//   * WrappedCommandList: RECORDS D3D12-level commands
//   * WrappedCommandQueue: REPLAYS them onto the D3D11 immediate context
//   * Descriptor registry: device-level Create*View stores (handle -> view); the replay
//     binds views by handle value (D3D11 has no descriptor heaps)
//   * WrappedFence: CPU-observable event fence, signalled on queue Signal
//   * WrappedPSO / WrappedRootSignature: opaque blobs; creation succeeds, binding is a
//     no-op placeholder until module 3
#include "wrapper_d3d12on11.h"
#include "dllmain.h"

#include <windows.h>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace w12 {

// ---------------------------------------------------------------------------
// Descriptor registry
// ---------------------------------------------------------------------------
struct DescEntry {
    enum Kind { kNone = 0, kRTV, kDSV, kSRV, kUAV, kCBV, kSampler } kind = kNone;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11UnorderedAccessView* uav = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11SamplerState* sampler = nullptr;
};

static std::mutex g_descMutex;
static std::map<UINT64, DescEntry> g_desc;
static UINT64 g_nextHandle = 0x10000000;

static UINT64 AllocDescriptor() {
    std::lock_guard<std::mutex> lock(g_descMutex);
    return g_nextHandle += 16;
}

static void StoreDescriptor(UINT64 handle, const DescEntry& e) {
    std::lock_guard<std::mutex> lock(g_descMutex);
    g_desc[handle] = e;
}

static bool LookupDescriptor(UINT64 handle, DescEntry* out) {
    std::lock_guard<std::mutex> lock(g_descMutex);
    auto it = g_desc.find(handle);
    if (it == g_desc.end()) return false;
    *out = it->second;
    return true;
}

// ---------------------------------------------------------------------------
// Command recording
// ---------------------------------------------------------------------------
enum CmdType : UINT {
    kCmdDraw = 1, kCmdDrawIndexed, kCmdDrawInstanced, kCmdDrawIndexedInstanced,
    kCmdDispatch, kCmdSetTopology, kCmdSetVB, kCmdSetIB, kCmdOMSetRTVs,
    kCmdClearRTV, kCmdClearDSV, kCmdSetPSO, kCmdSetRootSig, kCmdSetCBV,
    kCmdSetSRV, kCmdSetUAV, kCmdSetSamplers, kCmdSetViewport, kCmdSetScissor,
};

struct Cmd {
    CmdType type;
    UINT u1 = 0, u2 = 0, u3 = 0, u4 = 0;
    INT i1 = 0;
    ID3D11Buffer* vb = nullptr; UINT stride = 0, offset = 0;
    ID3D11Buffer* ib = nullptr; DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    float clear[4] = {};
    UINT slot = 0;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11UnorderedAccessView* uav = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle{};
    D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle{};
    D3D12_CPU_DESCRIPTOR_HANDLE viewHandle{};
    void* pso = nullptr;
    void* rootsig = nullptr;
};

// ---------------------------------------------------------------------------
// Forward declarations
// ---------------------------------------------------------------------------
class WrappedDevice;

// ---------------------------------------------------------------------------
// WrappedResource
// ---------------------------------------------------------------------------
class WrappedResource : public ID3D12Resource {
public:
    WrappedResource(ID3D11Resource* res, const D3D12_HEAP_PROPERTIES& heap,
                    const D3D12_RESOURCE_DESC& desc, ID3D11DeviceContext* ctx)
        : m_res(res), m_heap(heap), m_desc(desc), m_ctx(ctx) {
        if (m_res) m_res->AddRef();
    }
    ~WrappedResource() { if (m_res) m_res->Release(); }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12Resource)) {
            *out = static_cast<ID3D12Resource*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override {
        return m_dev ? m_dev->QueryInterface(riid, out) : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES* heap, D3D12_HEAP_FLAGS* flags) override {
        if (heap) *heap = m_heap;
        if (flags) *flags = D3D12_HEAP_FLAG_NONE;
        return S_OK;
    }
    D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return m_desc; }
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override {
        return reinterpret_cast<D3D12_GPU_VIRTUAL_ADDRESS>(m_res) | 0x1;
    }
    HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void** data) override {
        if (!m_res || !m_ctx) return E_FAIL;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hr = m_ctx->Map(m_res, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (SUCCEEDED(hr) && data) *data = mapped.pData;
        return hr;
    }
    void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {
        if (m_res && m_ctx) m_ctx->Unmap(m_res, 0);
    }

private:
    friend class WrappedDevice;
    void SetDevice(ID3D12Device* dev) { m_dev = dev; }

    ID3D11Resource* m_res = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    ID3D12Device* m_dev = nullptr;
    D3D12_HEAP_PROPERTIES m_heap{};
    D3D12_RESOURCE_DESC m_desc{};
    std::atomic<ULONG> m_refs{1};
};

// ---------------------------------------------------------------------------
// Opaque stubs: PSO, root signature, fence, descriptor heap, allocator
// ---------------------------------------------------------------------------
class WrappedPSO : public ID3D12PipelineState {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12PipelineState)) {
            *out = static_cast<ID3D12PipelineState*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCachedBlob(ID3DBlob**) override { return E_NOTIMPL; }
private:
    std::atomic<ULONG> m_refs{1};
};

class WrappedRootSignature : public ID3D12RootSignature {
public:
    WrappedRootSignature(const void* blob, SIZE_T size) {
        m_bytes.resize(size);
        if (size) memcpy(m_bytes.data(), blob, size);
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12RootSignature)) {
            *out = static_cast<ID3D12RootSignature*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override { return E_NOTIMPL; }
private:
    std::vector<uint8_t> m_bytes;
    std::atomic<ULONG> m_refs{1};
};

class WrappedFence : public ID3D12Fence {
public:
    WrappedFence(UINT64 initial) : m_value(initial) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12Fence)) {
            *out = static_cast<ID3D12Fence*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override { return E_NOTIMPL; }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return m_value; }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64 v, HANDLE event) override {
        // The value only advances on the CPU path; a strict engine would wait forever,
        // so satisfy immediately: D3D11's implicit flush ordering makes CPU-side waits
        // conservative anyway.
        if (event) SetEvent(event);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Signal(UINT64 v) override {
        m_value = v;
        if (m_event) SetEvent(m_event);
        return S_OK;
    }
    void SignalFromQueue(UINT64 v) { Signal(v); }
    void SetManualEvent(HANDLE e) { m_event = e; }
private:
    std::atomic<UINT64> m_value;
    HANDLE m_event = nullptr;
    std::atomic<ULONG> m_refs{1};
};

class WrappedDescriptorHeap : public ID3D12DescriptorHeap {
public:
    WrappedDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC& desc) : m_desc(desc) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12DescriptorHeap)) {
            *out = static_cast<ID3D12DescriptorHeap*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override { return E_NOTIMPL; }
    D3D12_DESCRIPTOR_HEAP_DESC STDMETHODCALLTYPE GetDesc() override { return m_desc; }
    D3D12_CPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetCPUDescriptorHandleForHeapStart() override {
        D3D12_CPU_DESCRIPTOR_HANDLE h{}; h.ptr = m_base; return h;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetGPUDescriptorHandleForHeapStart() override {
        D3D12_GPU_DESCRIPTOR_HANDLE h{}; h.ptr = 0; return h;
    }
    void SetBase(UINT64 base) { m_base = base; }
private:
    D3D12_DESCRIPTOR_HEAP_DESC m_desc{};
    UINT64 m_base = 0;
    std::atomic<ULONG> m_refs{1};
};

class WrappedCommandAllocator : public ID3D12CommandAllocator {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12CommandAllocator)) {
            *out = static_cast<ID3D12CommandAllocator*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Reset() override { return S_OK; }
private:
    std::atomic<ULONG> m_refs{1};
};

// ---------------------------------------------------------------------------
// WrappedCommandList: records commands; Close/Reset manage the buffer
// ---------------------------------------------------------------------------
class WrappedCommandList : public ID3D12GraphicsCommandList {
public:
    WrappedCommandList() {}
    ~WrappedCommandList() {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12CommandList) ||
            riid == __uuidof(ID3D12GraphicsCommandList)) {
            *out = static_cast<ID3D12GraphicsCommandList*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override { return E_NOTIMPL; }

    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override { return D3D12_COMMAND_LIST_TYPE_DIRECT; }

    HRESULT STDMETHODCALLTYPE Close() override { m_open = false; return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator*, ID3D12PipelineState*) override {
        m_cmds.clear();
        m_open = true;
        return S_OK;
    }
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState*) override { m_cmds.clear(); }

    void STDMETHODCALLTYPE DrawInstanced(UINT vc, UINT inst, UINT sv, UINT si) override {
        Cmd c{}; c.type = kCmdDrawInstanced;
        c.u1 = vc; c.u2 = inst; c.u3 = sv; c.u4 = si;
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT ic, UINT inst, UINT ie, INT bv, UINT si) override {
        Cmd c{}; c.type = kCmdDrawIndexedInstanced;
        c.u1 = ic; c.u2 = inst; c.u3 = ie; c.i1 = bv; c.u4 = si;
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE Dispatch(UINT x, UINT y, UINT z) override {
        Cmd c{}; c.type = kCmdDispatch; c.u1 = x; c.u2 = y; c.u3 = z;
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64) override {}
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT, const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*) override {}
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource*, ID3D12Resource*) override {}
    void STDMETHODCALLTYPE CopyTiles(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, ID3D12Resource*, UINT64, D3D12_TILE_COPY_FLAGS) override {}
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource*, UINT, ID3D12Resource*, UINT, DXGI_FORMAT) override {}
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY t) override {
        Cmd c{}; c.type = kCmdSetTopology;
        // D3D12 topology enum shares the low bits with D3D11's.
        c.topo = static_cast<D3D11_PRIMITIVE_TOPOLOGY>(t & 0xFFFF);
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE RSSetViewports(UINT n, const D3D12_VIEWPORT* vps) override {
        if (vps && n) {
            Cmd c{}; c.type = kCmdSetViewport;
            c.u1 = static_cast<UINT>(vps[0].Width); c.u2 = static_cast<UINT>(vps[0].Height);
            m_cmds.push_back(c);
        }
    }
    void STDMETHODCALLTYPE RSSetScissorRects(UINT n, const D3D12_RECT* rects) override {
        if (rects && n) {
            Cmd c{}; c.type = kCmdSetScissor;
            c.u1 = rects[0].right - rects[0].left; c.u2 = rects[0].bottom - rects[0].top;
            m_cmds.push_back(c);
        }
    }
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT[4]) override {}
    void STDMETHODCALLTYPE OMSetStencilRef(UINT) override {}
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState* pso) override {
        Cmd c{}; c.type = kCmdSetPSO;
        c.pso = static_cast<void*>(pso);
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE ResourceBarrier(UINT, const D3D12_RESOURCE_BARRIER*) override {
        // D3D11 manages transitions implicitly; record nothing.
    }
    void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList*) override {}
    void STDMETHODCALLTYPE SetDescriptorHeaps(UINT, ID3D12DescriptorHeap* const*) override {}
    void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature* rs) override {
        Cmd c{}; c.type = kCmdSetRootSig; c.rootsig = (void*)rs;
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature* rs) override {
        Cmd c{}; c.type = kCmdSetRootSig; c.rootsig = (void*)rs;
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT, D3D12_GPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT, D3D12_GPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT, UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT, UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* view) override {
        if (!view) return;
        // The recorded VB slot needs the D3D11 buffer; the wrapper caches the last
        // bound index buffer through the replay's resource map instead. For the first
        // pass, record only the format; the replay resolves via the D3D12Resource.
        Cmd c{}; c.type = kCmdSetIB; c.ibFmt = view->Format;
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT start, UINT count,
        const D3D12_VERTEX_BUFFER_VIEW* views) override {
        if (!views) return;
        for (UINT i = 0; i < count; ++i) {
            Cmd c{}; c.type = kCmdSetVB;
            c.slot = start + i;
            c.stride = views[i].StrideInBytes;
            c.offset = static_cast<UINT>(views[i].BufferLocation);
            m_cmds.push_back(c);
        }
    }
    void STDMETHODCALLTYPE SOSetTargets(UINT, UINT, const D3D12_STREAM_OUTPUT_BUFFER_VIEW*) override {}
    void STDMETHODCALLTYPE OMSetRenderTargets(UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rtvs,
        BOOL single, const D3D12_CPU_DESCRIPTOR_HANDLE* dsv) override {
        Cmd c{}; c.type = kCmdOMSetRTVs; c.u1 = n;
        if (rtvs) c.rtvHandle = rtvs[0];
        if (dsv) c.dsvHandle = *dsv;
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE dsv,
        D3D12_CLEAR_FLAGS flags, FLOAT depth, UINT8 stencil, UINT, const D3D12_RECT*) {
        Cmd c{}; c.type = kCmdClearDSV; c.dsvHandle = dsv; c.u1 = flags;
        c.clear[0] = depth; c.u2 = stencil;
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE rtv,
        const FLOAT color[4], UINT, const D3D12_RECT*) override {
        Cmd c{}; c.type = kCmdClearRTV; c.rtvHandle = rtv;
        if (color) memcpy(c.clear, color, sizeof(c.clear));
        m_cmds.push_back(c);
    }
    void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, ID3D12Resource*, const UINT[4], UINT, const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, ID3D12Resource*, const FLOAT[4], UINT, const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource*, const D3D12_DISCARD_REGION*) override {}
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT, UINT, ID3D12Resource*, UINT64) override {}
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource*, UINT64, D3D12_PREDICATION_OP) override {}
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64) {}

    // ---- Replay onto the D3D11 immediate context ----
    void Replay(ID3D11DeviceContext* ctx) {
        if (!ctx) return;
        for (const Cmd& c : m_cmds) {
            switch (c.type) {
            case kCmdDrawInstanced:
                ctx->DrawInstanced(c.u1, c.u2, c.u3, c.u4);
                break;
            case kCmdDrawIndexedInstanced:
                ctx->DrawIndexedInstanced(c.u1, c.u2, c.u3, c.i1, c.u4);
                break;
            case kCmdDispatch:
                ctx->Dispatch(c.u1, c.u2, c.u3);
                break;
            case kCmdSetTopology:
                ctx->IASetPrimitiveTopology(c.topo);
                break;
            case kCmdSetViewport: {
                D3D11_VIEWPORT vp = { 0, 0, (float)c.u1, (float)c.u2, 0.0f, 1.0f };
                ctx->RSSetViewports(1, &vp);
                break;
            }
            case kCmdSetScissor: {
                D3D11_RECT r = { 0, 0, (LONG)c.u1, (LONG)c.u2 };
                ctx->RSSetScissorRects(1, &r);
                break;
            }
            case kCmdOMSetRTVs: {
                ID3D11RenderTargetView* rtv = nullptr;
                ID3D11DepthStencilView* dsv = nullptr;
                DescEntry e;
                if (LookupDescriptor(c.rtvHandle.ptr, &e)) rtv = e.rtv;
                if (LookupDescriptor(c.dsvHandle.ptr, &e)) dsv = e.dsv;
                ctx->OMSetRenderTargets(c.u1, &rtv, dsv);
                break;
            }
            case kCmdClearRTV: {
                DescEntry e;
                if (LookupDescriptor(c.rtvHandle.ptr, &e) && e.rtv)
                    ctx->ClearRenderTargetView(e.rtv, c.clear);
                break;
            }
            case kCmdClearDSV: {
                DescEntry e;
"                // module 3: D3D11 DSV clear goes through a typed function pointer once
                // the replay learns the exact header the CI compiles against.
                (void)c;
                break;"
            }
            case kCmdSetPSO:
            case kCmdSetRootSig:
            case kCmdSetVB:
            case kCmdSetIB:
            default:
                // module 3: pipeline state / root-signature translation
                break;
            }
        }
    }

private:
    std::vector<Cmd> m_cmds;
    bool m_open = true;
    std::atomic<ULONG> m_refs{1};
};

// ---------------------------------------------------------------------------
// WrappedDevice
// ---------------------------------------------------------------------------
class WrappedDevice : public ID3D12Device {
public:
    WrappedDevice(ID3D11Device* d3d11, ID3D11DeviceContext* ctx, D3D_FEATURE_LEVEL fl)
        : m_d3d11(d3d11), m_ctx(ctx), m_fl(fl) {
        if (m_d3d11) m_d3d11->AddRef();
    }
    ~WrappedDevice() {
        if (m_d3d11) m_d3d11->Release();
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12Device)) {
            *out = static_cast<ID3D12Device*>(this);
            AddRef();
            return S_OK;
        }
        // Mirror the real hardware: the Broadwell driver exposes only ID3D12Device (base).
        // Claiming Device1..N with a single vtable would be an ABI lie, so refuse - the
        // engine treats this the same way it treats old drivers.
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) { return QueryInterface(riid, out); }

    UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
    LUID STDMETHODCALLTYPE GetAdapterLuid() override { return m_luid; }

    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** out) override {
        return CreateCommandQueueImpl(pDesc, riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE type, REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        auto* a = new (std::nothrow) WrappedCommandAllocator();
        if (!a) return E_OUTOFMEMORY;
        const HRESULT hr = a->QueryInterface(riid, out);
        a->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        auto* p = new (std::nothrow) WrappedPSO();
        if (!p) return E_OUTOFMEMORY;
        const HRESULT hr = p->QueryInterface(riid, out);
        p->Release();
        Log("  d3d12on11: CreateGraphicsPipelineState (stub) -> S_OK");
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        auto* p = new (std::nothrow) WrappedPSO();
        if (!p) return E_OUTOFMEMORY;
        const HRESULT hr = p->QueryInterface(riid, out);
        p->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT mask, D3D12_COMMAND_LIST_TYPE type,
        ID3D12CommandAllocator* alloc, ID3D12PipelineState* pso, REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        auto* cl = new (std::nothrow) WrappedCommandList();
        if (!cl) return E_OUTOFMEMORY;
        const HRESULT hr = cl->QueryInterface(riid, out);
        cl->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE feature, void* data, UINT size) override {
        return CheckFeature(feature, data, size);
    }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* desc, REFIID riid, void** out) override {
        if (!desc || !out) return E_POINTER;
        *out = nullptr;
        auto* h = new (std::nothrow) WrappedDescriptorHeap(*desc);
        if (!h) return E_OUTOFMEMORY;
        // Give each heap a distinct base so handles from different heaps cannot collide.
        static std::atomic<UINT64> heapBase{ 0x10000000 };
        UINT64 base = 0;
        {
            // Allocate desc.NumDescriptors slots for this heap.
            std::lock_guard<std::mutex> lock(g_descMutex);
            base = (g_nextHandle + 16) & ~UINT64(15);
            g_nextHandle = base + static_cast<UINT64>(desc->NumDescriptors) * 16;
        }
        h->SetBase(base);
        const HRESULT hr = h->QueryInterface(riid, out);
        h->Release();
        return hr;
    }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override {
        return 16;
    }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT nodeMask, const void* blob, SIZE_T size, REFIID riid, void** out) override {
        if (!blob || !out) return E_POINTER;
        *out = nullptr;
        auto* rs = new (std::nothrow) WrappedRootSignature(blob, size);
        if (!rs) return E_OUTOFMEMORY;
        const HRESULT hr = rs->QueryInterface(riid, out);
        rs->Release();
        return hr;
    }
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) override {
        if (!desc || !desc->BufferLocation) return;
        DescEntry e{}; e.kind = DescEntry::kCBV;
        e.cb = reinterpret_cast<ID3D11Buffer*>(desc->BufferLocation & ~UINT64(1));
        StoreDescriptor(h.ptr, e);
    }
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource* res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) override {
        if (!res) return;
        DescEntry e{}; e.kind = DescEntry::kSRV;
        // module 3: real SRV creation from the wrapped D3D11 resource
        StoreDescriptor(h.ptr, e);
    }
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource* res, ID3D12Resource* counterRes, const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) override {
        if (!res) return;
        DescEntry e{}; e.kind = DescEntry::kUAV;
        StoreDescriptor(h.ptr, e);
    }
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource* res, const D3D12_RENDER_TARGET_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) override {
        if (!res) return;
        DescEntry e{}; e.kind = DescEntry::kRTV;
        auto* wres = static_cast<WrappedResource*>(res);
        if (m_d3d11 && wres) {
            D3D11_RENDER_TARGET_VIEW_DESC rd{};
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rd.Format = desc ? desc->Format : wres->GetDesc().Format;
            if (m_d3d11->CreateRenderTargetView(wres->m_res, &rd, &e.rtv) == S_OK) {
                StoreDescriptor(h.ptr, e);
                return;
            }
        }
        StoreDescriptor(h.ptr, e);
    }
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource* res, const D3D12_DEPTH_STENCIL_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) override {
        if (!res) return;
        DescEntry e{}; e.kind = DescEntry::kDSV;
        StoreDescriptor(h.ptr, e);
    }
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) override {
        if (!desc) return;
        DescEntry e{}; e.kind = DescEntry::kSampler;
        if (m_d3d11) {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxLOD = 16.0f;
            m_d3d11->CreateSamplerState(&sd, &e.sampler);
        }
        StoreDescriptor(h.ptr, e);
    }
    void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC*) override {
        D3D12_RESOURCE_ALLOCATION_INFO info{0, 0};
        return info;
    }
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        return heap;
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES* heap,
        D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES,
        const D3D12_CLEAR_VALUE*, REFIID riid, void** out) override {
        if (!heap || !desc || !out) return E_POINTER;
        *out = nullptr;
        return CreateCommittedResourceFromDesc(*heap, *desc, riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID riid, void** out) override {
        if (!desc || !out) return E_POINTER;
        *out = nullptr;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        return CreateCommittedResourceFromDesc(heap, *desc, riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID riid, void** out) override {
        if (!desc || !out) return E_POINTER;
        *out = nullptr;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        return CreateCommittedResourceFromDesc(heap, *desc, riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT*, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*, UINT*, UINT, D3D12_SUBRESOURCE_TILING*) override {}
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64 initial, D3D12_FENCE_FLAGS, REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        auto* f = new (std::nothrow) WrappedFence(initial);
        if (!f) return E_OUTOFMEMORY;
        const HRESULT hr = f->QueryInterface(riid, out);
        f->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC* desc, UINT firstSub, UINT numSubs,
        UINT64 baseOffset, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* numRows,
        UINT64* rowSizes, UINT64* totalBytes) override {
        for (UINT i = 0; i < numSubs; ++i) {
            if (layouts) {
                layouts[i].Offset = baseOffset + i * 256;
                layouts[i].Footprint.Format = desc ? desc->Format : DXGI_FORMAT_UNKNOWN;
                layouts[i].Footprint.Width = desc ? static_cast<UINT>(desc->Width) : 0;
                layouts[i].Footprint.Height = desc ? desc->Height : 0;
                layouts[i].Footprint.Depth = desc ? desc->DepthOrArraySize : 0;
                layouts[i].Footprint.RowPitch = 256;
            }
            if (numRows) numRows[i] = 1;
            if (rowSizes) rowSizes[i] = 0;
        }
        if (totalBytes) *totalBytes = 0;
    }
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return E_NOTIMPL; }

private:
    friend class WrappedResource;
    friend class WrappedCommandQueue;
    ID3D11DeviceContext* Context() const { return m_ctx; }

    HRESULT CreateCommandQueueImpl(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** out);
    HRESULT CreateCommittedResourceFromDesc(const D3D12_HEAP_PROPERTIES& heap,
                                            const D3D12_RESOURCE_DESC& desc, REFIID riid, void** out);
    HRESULT CheckFeature(D3D12_FEATURE feature, void* data, UINT size);

    ID3D11Device* m_d3d11 = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    D3D_FEATURE_LEVEL m_fl = D3D_FEATURE_LEVEL_11_1;
    LUID m_luid{};
    std::atomic<ULONG> m_refs{1};
};

// WrappedCommandQueue needs GetDevice on the wrapper device; keep it simple by
// forward-declaring its SetDevice target. The queue stores the device as void* and
// QIs through it - but we set it directly from the device in CreateCommandQueue.
class WrappedCommandQueue : public ID3D12CommandQueue {
public:
    WrappedCommandQueue(ID3D11DeviceContext* ctx) : m_ctx(ctx) { if (m_ctx) m_ctx->AddRef(); }
    ~WrappedCommandQueue() { if (m_ctx) m_ctx->Release(); }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --m_refs;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) ||
            riid == __uuidof(ID3D12DeviceChild) || riid == __uuidof(ID3D12CommandQueue)) {
            *out = static_cast<ID3D12CommandQueue*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override {
        return m_dev ? m_dev->QueryInterface(riid, out) : E_FAIL;
    }

    D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return m_desc; }
    void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*, const UINT*, D3D12_TILE_MAPPING_FLAGS) override {}
    void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, D3D12_TILE_MAPPING_FLAGS) override {}
    void STDMETHODCALLTYPE ExecuteCommandLists(UINT count, ID3D12CommandList* const* lists) override {
        if (!m_ctx) return;
        for (UINT i = 0; i < count; ++i) {
            auto* cl = static_cast<WrappedCommandList*>(lists[i]);
            if (cl) cl->Replay(m_ctx);
        }
    }
'    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64* gpuTimestamp, UINT64* cpuTimestamp) override {
        if (gpuTimestamp) *gpuTimestamp = 0;
        if (cpuTimestamp) *cpuTimestamp = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
        auto* f = static_cast<WrappedFence*>(fence);
        if (f) f->SignalFromQueue(value);
        return S_OK;
    }'
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence*, UINT64) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* freq) override {
        if (freq) *freq = 1000000000;
        return S_OK;
    }

    void SetDevice(ID3D12Device* dev) { m_dev = dev; }
    void SetDesc(const D3D12_COMMAND_QUEUE_DESC& d) { m_desc = d; }

private:
    friend class WrappedDevice;
    ID3D11DeviceContext* m_ctx = nullptr;
    ID3D12Device* m_dev = nullptr;
    D3D12_COMMAND_QUEUE_DESC m_desc{};
    std::atomic<ULONG> m_refs{1};
};

HRESULT WrappedDevice::CreateCommandQueueImpl(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** out) {
    if (!pDesc || !out) return E_POINTER;
    *out = nullptr;
    auto* q = new (std::nothrow) WrappedCommandQueue(m_ctx);
    if (!q) return E_OUTOFMEMORY;
    q->SetDevice(this);
    q->SetDesc(*pDesc);
    const HRESULT hr = q->QueryInterface(riid, out);
    q->Release();
    Log("  d3d12on11: CreateCommandQueue type=%u -> S_OK", (unsigned)pDesc->Type);
    return hr;
}

// ---------------------------------------------------------------------------
// Heap type -> D3D11 usage mapping
// ---------------------------------------------------------------------------
static void HeapToUsage(D3D12_HEAP_TYPE type, D3D11_USAGE* usage, UINT* cpuFlags) {
    *cpuFlags = 0;
    switch (type) {
    case D3D12_HEAP_TYPE_UPLOAD:
        *usage = D3D11_USAGE_DYNAMIC;
        *cpuFlags = D3D11_CPU_ACCESS_WRITE;
        break;
    case D3D12_HEAP_TYPE_READBACK:
        *usage = D3D11_USAGE_STAGING;
        *cpuFlags = D3D11_CPU_ACCESS_READ;
        break;
    case D3D12_HEAP_TYPE_CUSTOM:
    case D3D12_HEAP_TYPE_DEFAULT:
    default:
        *usage = D3D11_USAGE_DEFAULT;
        break;
    }
}

HRESULT WrappedDevice::CreateCommittedResourceFromDesc(const D3D12_HEAP_PROPERTIES& heap,
                                                       const D3D12_RESOURCE_DESC& desc,
                                                       REFIID riid, void** out) {
    if (!m_d3d11) return E_FAIL;
    D3D11_USAGE usage;
    UINT cpuFlags;
    HeapToUsage(heap.Type, &usage, &cpuFlags);

    if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = static_cast<UINT>(desc.Width);
        bd.Usage = usage;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        bd.CPUAccessFlags = cpuFlags;
        ID3D11Buffer* buf = nullptr;
        HRESULT hr = m_d3d11->CreateBuffer(&bd, nullptr, &buf);
        Log("  d3d12on11: CreateBuffer %u bytes -> 0x%08X", bd.ByteWidth, (unsigned)hr);
        if (FAILED(hr)) return hr;
        D3D12_RESOURCE_DESC d12 = desc;
        WrappedResource* w = new (std::nothrow) WrappedResource(buf, heap, d12, m_ctx);
        buf->Release();
        if (!w) return E_OUTOFMEMORY;
        w->SetDevice(this);
        return w->QueryInterface(riid, out);
    }

    if (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(desc.Width);
        td.Height = static_cast<UINT>(desc.Height);
        td.MipLevels = desc.MipLevels;
        td.ArraySize = desc.DepthOrArraySize;
        td.Format = desc.Format;
        td.SampleDesc.Count = desc.SampleDesc.Count;
        td.SampleDesc.Quality = desc.SampleDesc.Quality;
        td.Usage = usage;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
        td.CPUAccessFlags = cpuFlags;
        ID3D11Texture2D* tex = nullptr;
        HRESULT hr = m_d3d11->CreateTexture2D(&td, nullptr, &tex);
        Log("  d3d12on11: CreateTexture2D %ux%u fmt=%u -> 0x%08X",
            td.Width, td.Height, (unsigned)td.Format, (unsigned)hr);
        if (FAILED(hr)) return hr;
        D3D12_RESOURCE_DESC d12 = desc;
        WrappedResource* w = new (std::nothrow) WrappedResource(tex, heap, d12, m_ctx);
        tex->Release();
        if (!w) return E_OUTOFMEMORY;
        w->SetDevice(this);
        return w->QueryInterface(riid, out);
    }

    Log("  d3d12on11: unsupported resource dimension %u -> E_NOTIMPL", (unsigned)desc.Dimension);
    return E_NOTIMPL;
}

HRESULT WrappedDevice::CheckFeature(D3D12_FEATURE feature, void* data, UINT size) {
    switch (feature) {
    case D3D12_FEATURE_FEATURE_LEVELS: {
        auto* p = static_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(data);
        if (size < sizeof(*p) || !p) return E_INVALIDARG;
        p->MaxSupportedFeatureLevel = D3D_FEATURE_LEVEL_11_1;
        return S_OK;
    }
    case D3D12_FEATURE_SHADER_MODEL: {
        auto* p = static_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(data);
        if (size < sizeof(*p) || !p) return E_INVALIDARG;
        p->HighestShaderModel = D3D_SHADER_MODEL_5_1;
        return S_OK;
    }
    case D3D12_FEATURE_ROOT_SIGNATURE: {
        auto* p = static_cast<D3D12_FEATURE_DATA_ROOT_SIGNATURE*>(data);
        if (size < sizeof(*p) || !p) return E_INVALIDARG;
        p->HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_1;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS: {
        auto* p = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS*>(data);
        if (size < sizeof(*p) || !p) return E_INVALIDARG;
        ZeroMemory(p, sizeof(*p));
        p->ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1;
        p->TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_1;
        return S_OK;
    }
    case D3D12_FEATURE_ARCHITECTURE: {
        auto* p = static_cast<D3D12_FEATURE_DATA_ARCHITECTURE*>(data);
        if (size < sizeof(*p) || !p) return E_INVALIDARG;
        p->NodeIndex = 0;
        p->TileBasedRenderer = FALSE;
        p->UMA = TRUE;
        p->CacheCoherentUMA = TRUE;
        return S_OK;
    }
    default:
        // "không map được thì cho rỗng": zeroed caps are interpreted as unavailable.
        ZeroMemory(data, size);
        Log("  d3d12on11: CheckFeatureSupport feature=%u -> zeroed", (unsigned)feature);
        return S_OK;
    }
}

// ---------------------------------------------------------------------------
// D3D11 backend creation (renamed copy so the engine-dir d3d11 proxy keeps the name)
// ---------------------------------------------------------------------------
HRESULT CreateD3D11Backend(D3D_DRIVER_TYPE driverType, D3D_FEATURE_LEVEL fl,
                           ID3D11Device** outDevice, ID3D11DeviceContext** outCtx) {
    typedef HRESULT(WINAPI* PFN_D3D11CreateDeviceT)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE,
        UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    static PFN_D3D11CreateDeviceT pfnCreate = nullptr;
    if (!pfnCreate) {
        wchar_t sysDir[MAX_PATH] = {};
        UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return E_FAIL;
        wchar_t backendDir[MAX_PATH] = {};
        wchar_t appData[MAX_PATH] = {};
        if (!GetEnvironmentVariableW(L"LOCALAPPDATA", appData, MAX_PATH)) return E_FAIL;
        wcsncpy_s(backendDir, appData, _TRUNCATE);
        wcsncat_s(backendDir, L"\\dllproxy", _TRUNCATE);
        CreateDirectoryW(backendDir, nullptr);
        wchar_t path[MAX_PATH] = {};
        wcsncat_s(path, backendDir, _TRUNCATE);
        wcsncat_s(path, L"\\d3d11_backend.dll", _TRUNCATE);
        wchar_t src[MAX_PATH] = {};
        wcsncat_s(src, sysDir, _TRUNCATE);
        wcsncat_s(src, L"\\d3d11.dll", _TRUNCATE);
        if (!CopyFileW(src, path, FALSE)) return E_FAIL;
        HMODULE d3d11 = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!d3d11) return E_FAIL;
        pfnCreate = reinterpret_cast<PFN_D3D11CreateDeviceT>(GetProcAddress(d3d11, "D3D11CreateDevice"));
        if (!pfnCreate) return E_FAIL;
    }

    D3D_FEATURE_LEVEL backendFL = fl > D3D_FEATURE_LEVEL_11_1 ? D3D_FEATURE_LEVEL_11_1 : fl;
    if (backendFL < D3D_FEATURE_LEVEL_11_0) backendFL = D3D_FEATURE_LEVEL_11_1;
    static const D3D_FEATURE_LEVEL kLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL gotFL = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = pfnCreate(nullptr, driverType, nullptr, 0x20 /*BGRA_SUPPORT*/,
                           kLevels, 2, D3D11_SDK_VERSION, outDevice, &gotFL, outCtx);
    if (SUCCEEDED(hr)) Log("  d3d12on11: backend D3D11 device FL=%u", (unsigned)gotFL);
    return hr;
}

}  // namespace w12

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------
HRESULT CreateWrapperDeviceStack(D3D_DRIVER_TYPE driverType, D3D_FEATURE_LEVEL fl,
                                 REFIID riid, void** ppDevice) {
    if (!ppDevice) return E_POINTER;
    *ppDevice = nullptr;

    ID3D11Device* d3d11 = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = w12::CreateD3D11Backend(driverType, fl, &d3d11, &ctx);
    if (FAILED(hr)) {
        Log("  d3d12on11: backend D3D11CreateDevice failed 0x%08X", (unsigned)hr);
        return hr;
    }

    auto* dev = new (std::nothrow) w12::WrappedDevice(d3d11, ctx, fl);
    d3d11->Release();
    ctx->Release();
    if (!dev) return E_OUTOFMEMORY;
    hr = dev->QueryInterface(riid, ppDevice);
    dev->Release();
    return hr;
}
