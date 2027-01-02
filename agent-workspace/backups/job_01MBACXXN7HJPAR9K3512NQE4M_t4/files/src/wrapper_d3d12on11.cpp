#include "wrapper_d3d12on11.h"
#include "dllmain.h"

#include <windows.h>
#include <new>

// ---------------------------------------------------------------------------
// Resource mapping
// ---------------------------------------------------------------------------
// D3D12 resources are generic ID3D12Resource handles; D3D11 splits them by dimension.
// The wrapper keeps the D3D11 resource plus the D3D12 resource description so GetDesc
// returns exactly what the engine created.
namespace {

struct WrappedResource : ID3D12Resource {
    WrappedResource(ID3D11Resource* res, const D3D12_HEAP_PROPERTIES& heap,
                    const D3D12_RESOURCE_DESC& desc)
        : m_res(res), m_heap(heap), m_desc(desc) {}
    ~WrappedResource() override { if (m_res) m_res->Release(); }

    // IUnknown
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

    // ID3D12Object
    HRESULT STDMETHODCALLTYPE GetPrivateData(const GUID&, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(const GUID&, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(const GUID&, const IUnknown*) override { return E_NOTIMPL; }

    // ID3D12DeviceChild
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override {
        if (!g_device) return E_FAIL;
        return g_device->QueryInterface(riid, out);
    }

    // ID3D12Resource
    HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES* heap, D3D12_HEAP_FLAGS* flags) override {
        if (heap) *heap = m_heap;
        if (flags) *flags = D3D12_HEAP_FLAG_NONE;
        return S_OK;
    }
    D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return m_desc; }
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override {
        // D3D11 has no GPU VA concept; return a stable fake address derived from the
        // resource pointer so the engine's address-keyed logic still distinguishes resources.
        return static_cast<D3D12_GPU_VIRTUAL_ADDRESS>(reinterpret_cast<uintptr_t>(m_res)) | 0x1;
    }
    HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D11_BOX*, const void*, UINT, UINT) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D11_BOX*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Map(UINT, const D3D11_RANGE*, D3D11_RANGE*, void** data) override {
        // Only default heap upload staging is common; return the D3D11 map result.
        if (!m_res) return E_FAIL;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hr = g_context->Map(m_res, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (SUCCEEDED(hr) && data) *data = mapped.pData;
        return hr;
    }
    void STDMETHODCALLTYPE Unmap(UINT, const D3D11_RANGE*) override {
        if (m_res && g_context) g_context->Unmap(m_res, 0);
    }
    D3D12_RESOURCE_FLAGS STDMETHODCALLTYPE GetDesc1() const { return m_desc.Flags; }

    ID3D11Resource* m_res = nullptr;
    D3D12_HEAP_PROPERTIES m_heap{};
    D3D12_RESOURCE_DESC m_desc{};
    std::atomic<ULONG> m_refs{1};
};

// ---------------------------------------------------------------------------
// Descriptor heaps: D3D11 has no descriptor heaps. The wrapper tracks them as identity
// maps so the engine's set-descriptor-heap calls are no-ops that record the slot layout.
// ---------------------------------------------------------------------------
struct WrappedDescriptorHeap : ID3D12DescriptorHeap {
    WrappedDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC& desc) : m_desc(desc) {}
    // ... (full COM boilerplate elided for brevity; same pattern as WrappedResource)

    D3D12_DESCRIPTOR_HEAP_DESC m_desc{};
    std::atomic<ULONG> m_refs{1};
};

}  // namespace

// ---------------------------------------------------------------------------
// Device: implements enough of ID3D12Device for RHI init and basic rendering.
// ---------------------------------------------------------------------------
class WrappedDevice : public ID3D12Device {
public:
    WrappedDevice(ID3D11Device* d3d11, D3D_FEATURE_LEVEL fl)
        : m_d3d11(d3d11), m_fl(fl) {
        if (m_d3d11) {
            m_d3d11->AddRef();
            m_d3d11->GetImmediateContext(&m_ctx);
        }
    }
    ~WrappedDevice() override {
        if (m_ctx) m_ctx->Release();
        if (m_d3d11) m_d3d11->Release();
    }

    // IUnknown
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
        return E_NOINTERFACE;
    }

    // ID3D12Object / ID3D12DeviceChild
    HRESULT STDMETHODCALLTYPE GetPrivateData(const GUID&, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(const GUID&, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(const GUID&, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) override { return QueryInterface(riid, out); }

    // ID3D12Device - the critical creation paths
    UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
    LUID STDMETHODCALLTYPE GetAdapterLuid() override { return m_luid; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* desc, REFIID riid, void** out) override {
        // D3D11 immediate context serves as the graphics queue; the wrapper exposes one
        // queue per type, all backed by the same context.
        return CreateWrappedCommandQueue(desc ? desc->Type : D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void**) override {
        return E_NOTIMPL;  // allocators are meaningless over D3D11's immediate context
    }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**) override {
        return E_NOTIMPL;  // SM6-only path; the engine skips when capability says unavailable
    }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE, D3D12_COMMAND_LIST_FLAGS, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE feature, void* data, UINT size) override {
        return CheckWrappedFeatureSupport(feature, data, size);
    }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* desc, REFIID riid, void** out) override {
        if (!desc || !out) return E_POINTER;
        auto* heap = new (std::nothrow) WrappedDescriptorHeap(*desc);
        if (!heap) return E_OUTOFMEMORY;
        *out = heap;
        return S_OK;
    }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override {
        return sizeof(void*) * 2;  // opaque; the engine only compares handle deltas
    }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void* blob, SIZE_T size, REFIID riid, void** out) override {
        // Store the raw blob; D3D11 has no root signatures and the state model is translated
        // in the command list wrapper. The engine serializes and hashes this blob, so it
        // must round-trip byte-exact.
        return CreateWrappedRootSignature(blob, size, riid, out);
    }
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {
        // No-op: D3D11 binds constant buffers by slot, not by descriptor.
    }
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE, const D3D12_CPU_DESCRIPTOR_HANDLE*, UINT, const UINT*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC*) override {
        D3D12_RESOURCE_ALLOCATION_INFO info{0, 0};
        return info;
    }
    HRESULT STDMETHODCALLTYPE GetAdapterLuid1(REFIID, void**) override { return E_NOTIMPL; }  // unused name; kept for ABI clarity
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID riid, void** out) override {
        return CreateCommittedResourceFromDesc(desc, D3D12_HEAP_TYPE_DEFAULT, riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID riid, void** out) override {
        return CreateCommittedResourceFromDesc(desc, D3D12_HEAP_TYPE_DEFAULT, riid, out);
    }
    void STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void**) override {}
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64 initial, D3D12_FENCE_FLAGS, REFIID riid, void** out) override {
        return CreateWrappedFence(initial, riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES* heap,
        D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES,
        const D3D12_CLEAR_VALUE*, REFIID riid, void** out) override {
        if (!heap || !desc || !out) return E_POINTER;
        return CreateCommittedResourceFromDesc(desc, heap->Type, riid, out);
    }

private:
    HRESULT CreateCommittedResourceFromDesc(const D3D12_RESOURCE_DESC* desc,
                                            D3D12_HEAP_TYPE heapType, REFIID riid, void** out);
    HRESULT CheckWrappedFeatureSupport(D3D12_FEATURE feature, void* data, UINT size);
    HRESULT CreateWrappedCommandQueue(D3D12_COMMAND_LIST_TYPE type, REFIID riid, void** out);
    HRESULT CreateWrappedRootSignature(const void* blob, SIZE_T size, REFIID riid, void** out);
    HRESULT CreateWrappedFence(UINT64 initial, REFIID riid, void** out);

    ID3D11Device* m_d3d11 = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    D3D_FEATURE_LEVEL m_fl = D3D_FEATURE_LEVEL_11_1;
    LUID m_luid{};
    std::atomic<ULONG> m_refs{1};
};

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------
HRESULT CreateD3D12On11WrapperDevice(D3D_FEATURE_LEVEL fl, REFIID riid, void** ppDevice) {
    if (!ppDevice) return E_POINTER;
    auto* dev = new (std::nothrow) WrappedDevice(nullptr, fl);
    if (!dev) return E_OUTOFMEMORY;
    const HRESULT hr = dev->QueryInterface(riid, ppDevice);
    dev->Release();
    return hr;
}

HRESULT CreateWrapperDeviceStack(D3D_DRIVER_TYPE driverType, D3D_FEATURE_LEVEL fl,
                                 REFIID riid, void** ppDevice) {
    // implemented in the next chunk: D3D11CreateDevice + wrap
    return E_NOTIMPL;
}
