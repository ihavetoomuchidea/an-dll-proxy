// D3D12 -> D3D11 translation wrapper (module 2: queue + command list record/replay).
//
// D3D12 is immediate-ish at the queue level; D3D11 is an immediate context. The
// correct bridge is: the wrapped command list RECORDS D3D12-level state/draw calls,
// and the wrapped command queue REPLAYS them onto the D3D11 immediate context when
// ExecuteCommandLists is invoked.
//
// Descriptor registry: device-level Create*View calls write (CPU handle -> view) into
// a global registry; the replay looks views up by handle value. Heap start handles are
// allocated from a bump counter at 0x1000000 with 16-byte increments, so handles are
// stable across heaps.
#include "wrapper_d3d12on11.h"
#include "dllmain.h"
#include "wrapper_state.h"

#include <windows.h>
#include <atomic>
#include <map>
#include <mutex>
#include <cstring>

namespace w12 {

// ---------------------------------------------------------------------------
// Descriptor registry
// ---------------------------------------------------------------------------
static std::mutex g_descMutex;
static std::map<UINT64, DescEntry> g_desc;
static UINT64 g_nextHandle = 0x10000000;

UINT64 AllocDescriptor() {
    std::lock_guard<std::mutex> lock(g_descMutex);
    return g_nextHandle += 16;
}

void StoreDescriptor(UINT64 handle, const DescEntry& e) {
    std::lock_guard<std::mutex> lock(g_descMutex);
    g_desc[handle] = e;
}

bool LookupDescriptor(UINT64 handle, DescEntry* out) {
    std::lock_guard<std::mutex> lock(g_descMutex);
    auto it = g_desc.find(handle);
    if (it == g_desc.end()) return false;
    *out = it->second;
    return true;
}

}  // namespace w12

// ---------------------------------------------------------------------------
// Command recording: a plain vector of typed commands
// ---------------------------------------------------------------------------
#include <vector>

namespace w12 {

enum CmdType : UINT {
    kCmdDraw = 1,
    kCmdDrawIndexed,
    kCmdDrawInstanced,
    kCmdDrawIndexedInstanced,
    kCmdDispatch,
    kCmdSetTopology,
    kCmdSetVB,
    kCmdSetIB,
    kCmdOMSetRTVs,
    kCmdClearRTV,
    kCmdClearDSV,
    kCmdSetPSO,
    kCmdSetRootSig,
    kCmdSetCBV,
    kCmdSetSRV,
    kCmdSetUAV,
    kCmdSetSamplers,
    kCmdIASetLayout,
    kCmdSetViewport,
    kCmdSetScissor,
    kCmdResourceBarrier,
    kCmdUpdateSubresource,
};

struct Cmd {
    CmdType type;
    UINT u1 = 0, u2 = 0, u3 = 0, u4 = 0;
    INT i1 = 0;
    UINT64 h1 = 0, h2 = 0;
    // vertex buffer payload
    ID3D11Buffer* vb = nullptr;
    UINT stride = 0, offset = 0;
    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
    // views
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    float clear[4] = {};
    // pipeline state / root signature (opaque blobs)
    void* pso = nullptr;
    void* rootsig = nullptr;
    // slot binding
    UINT slot = 0;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11UnorderedAccessView* uav = nullptr;
    ID3D11Buffer* cb = nullptr;
    // topology/layout
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    // barriers: none-op in replay
};

class WrappedCommandList;
class WrappedCommandQueue;

}  // namespace w12

#include "wrapper_wrapobj.h"

namespace w12 {

// ---------------------------------------------------------------------------
// Queue: owns the D3D11 immediate context; ExecuteCommandLists replays
// ---------------------------------------------------------------------------
class WrappedCommandQueue : public ID3D12CommandQueue {
public:
    WrappedCommandQueue(ID3D11DeviceContext* ctx) : m_ctx(ctx) { if (m_ctx) m_ctx->AddRef(); }
    ~WrappedCommandQueue() override { if (m_ctx) m_ctx->Release(); }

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
            auto* cl = static_cast<w12::WrappedCommandList*>(lists[i]);
            if (cl) cl->Replay(m_ctx);
        }
    }
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
        auto* f = static_cast<w12::WrappedFence*>(fence);
        if (f) f->SignalFromQueue(value);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence*, UINT64) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* freq) override {
        if (freq) *freq = 1000000000;  // nominal; D3D11 timestamps use this domain too
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClockInfo(UINT64*) override { return E_NOTIMPL; }
    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() const { return m_desc.Type; }

    void SetDevice(w12::WrappedDevice* dev) { m_dev = dev; }
    void SetDesc(const D3D12_COMMAND_QUEUE_DESC& d) { m_desc = d; }

private:
    friend class w12::WrappedDevice;
    ID3D11DeviceContext* m_ctx = nullptr;
    w12::WrappedDevice* m_dev = nullptr;
    D3D12_COMMAND_QUEUE_DESC m_desc{};
    std::atomic<ULONG> m_refs{1};
};

}  // namespace w12
