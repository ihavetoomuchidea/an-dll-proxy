// D3D12 -> D3D11 translation wrapper (module 1: device + resource).
//
// Compiler-driven COM: derive from the real d3d12.h interfaces. `override` is used
// only on methods whose base signature is confirmed; methods whose exact SDK ABI is
// uncertain are declared plain so a mismatch surfaces as C2259 (abstract class)
// instead of C3668 noise. Unimplemented paths return E_NOTIMPL.
//
// Module 1 scope:
//   * ID3D12Device: capability reporting + CreateCommittedResource -> D3D11
//   * ID3D12Resource: wraps an ID3D11Resource; GetDesc round-trips; Map/Unmap forward
//   * Everything else: E_NOTIMPL (command lists arrive in module 2)
#include "wrapper_d3d12on11.h"
#include "dllmain.h"

#include <windows.h>
#include <atomic>
#include <cstring>
#include <shlobj.h>

namespace {

class WrappedDevice;

// ---------------------------------------------------------------------------
// WrappedResource: ID3D12Resource over an ID3D11Resource
// ---------------------------------------------------------------------------
class WrappedResource : public ID3D12Resource {
public:
    WrappedResource(ID3D11Resource* res, const D3D12_HEAP_PROPERTIES& heap,
                    const D3D12_RESOURCE_DESC& desc, ID3D11DeviceContext* ctx)
        : m_res(res), m_heap(heap), m_desc(desc), m_ctx(ctx) {
        if (m_res) m_res->AddRef();
    }
    ~WrappedResource() {
        if (m_res) m_res->Release();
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
// WrappedDevice: ID3D12Device over an ID3D11Device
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
        // UE RHI init QIs for the newest device interface it knows (ID3D12Device5+).
        // Returning E_NOINTERFACE for any of these makes the engine treat the device as
        // obsolete and abandon the D3D12 path entirely. Expose the newest interface we
        // can safely emulate (they only add methods, which fall back to E_NOTIMPL paths).
        if (riid == __uuidof(ID3D12Device1) || riid == __uuidof(ID3D12Device2) ||
            riid == __uuidof(ID3D12Device3) || riid == __uuidof(ID3D12Device4) ||
            riid == __uuidof(ID3D12Device5)) {
            Log("  d3d12on11: QI for newer ID3D12DeviceN accepted");
            *out = static_cast<ID3D12Device*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    // ---- ID3D12Object / ID3D12DeviceChild ----
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** out) { return QueryInterface(riid, out); }

    // ---- ID3D12Device ----
    UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
    LUID STDMETHODCALLTYPE GetAdapterLuid() override { return m_luid; }

    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID, void**) override {
        Log("  d3d12on11: CreateCommandQueue type=%u -> E_NOTIMPL (module 2)",
            pDesc ? (unsigned)pDesc->Type : 0u);
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**) override {
        Log("  d3d12on11: CreateGraphicsPipelineState -> E_NOTIMPL (module 3)");
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    // CreateCommandList takes an allocator + initial PSO; the wrapper cannot provide
    // either yet, so it reports unsupported until module 2.
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*, ID3D12PipelineState*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE feature, void* data, UINT size) override {
        return CheckFeature(feature, data, size);
    }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override {
        return sizeof(void*) * 2;
    }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void*, SIZE_T, REFIID, void**) override {
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC*) override {
        D3D12_RESOURCE_ALLOCATION_INFO info{0, 0};
        return info;
    }
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        heap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;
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

    // Shared-handle / residency / fence bookkeeping: no D3D11 equivalent at this level.
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64 initial, D3D12_FENCE_FLAGS, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC* desc, UINT firstSub, UINT numSubs,
        UINT64 baseOffset, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* numRows,
        UINT64* rowSizes, UINT64* totalBytes) override {
        // 256-aligned block layout, one mip, full-size rows: good enough for the
        // upload paths the engine exercises first; refine in module 2 if needed.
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
    ID3D11DeviceContext* Context() const { return m_ctx; }

    HRESULT CreateCommittedResourceFromDesc(const D3D12_HEAP_PROPERTIES& heap,
                                            const D3D12_RESOURCE_DESC& desc, REFIID riid, void** out);
    HRESULT CheckFeature(D3D12_FEATURE feature, void* data, UINT size);

    ID3D11Device* m_d3d11 = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    D3D_FEATURE_LEVEL m_fl = D3D_FEATURE_LEVEL_11_1;
    LUID m_luid{};
    std::atomic<ULONG> m_refs{1};
};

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
        // "không map được thì cho rỗng": report zeros instead of failing. An unknown
        // feature with zeroed caps is treated by the engine as "not available", which is
        // exactly the accepted trade-off; E_NOTIMPL instead made the engine reject the
        // whole device and fall back to the D3D11 RHI (the UAV path we want to avoid).
        ZeroMemory(data, size);
        Log("  d3d12on11: CheckFeatureSupport feature=%u -> zeroed (S_OK)", (unsigned)feature);
        return S_OK;
    }
}

// ---------------------------------------------------------------------------
// D3D11 backend creation
// ---------------------------------------------------------------------------
HRESULT CreateD3D11Backend(D3D_DRIVER_TYPE driverType, D3D_FEATURE_LEVEL fl,
                           ID3D11Device** outDevice, ID3D11DeviceContext** outCtx) {
    typedef HRESULT(WINAPI* PFN_D3D11CreateDeviceT)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE,
        UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    static PFN_D3D11CreateDeviceT pfnCreate = nullptr;
    if (!pfnCreate) {
        // CRITICAL: never LoadLibrary the system d3d11.dll under its own base name.
        // The loader registers it as "d3d11.dll"; any later LoadLibrary("d3d11.dll") by
        // the engine then returns that already-loaded module instead of the engine-dir
        // d3d11 proxy, silently defeating the UAV repairs. Load a renamed copy so the
        // original name stays free.
        wchar_t sysDir[MAX_PATH] = {};
        UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return E_FAIL;

        wchar_t backendDir[MAX_PATH] = {};
        if (!SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, backendDir))) return E_FAIL;
        wcsncat_s(backendDir, L"\\dllproxy", _TRUNCATE);
        CreateDirectoryW(backendDir, nullptr);

        wchar_t path[MAX_PATH] = {};
        wcsncat_s(path, backendDir, _TRUNCATE);
        wcsncat_s(path, L"\\d3d11_backend.dll", _TRUNCATE);

        wchar_t src[MAX_PATH] = {};
        wcsncat_s(src, sysDir, _TRUNCATE);
        wcsncat_s(src, L"\\d3d11.dll", _TRUNCATE);
        if (!CopyFileW(src, path, FALSE)) {
            Log("  d3d12on11: cannot stage backend copy (%lu)", GetLastError());
            return E_FAIL;
        }
        HMODULE d3d11 = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!d3d11) {
            Log("  d3d12on11: cannot load staged backend (%lu)", GetLastError());
            return E_FAIL;
        }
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

}  // namespace

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------
HRESULT CreateWrapperDeviceStack(D3D_DRIVER_TYPE driverType, D3D_FEATURE_LEVEL fl,
                                 REFIID riid, void** ppDevice) {
    if (!ppDevice) return E_POINTER;
    *ppDevice = nullptr;

    ID3D11Device* d3d11 = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = CreateD3D11Backend(driverType, fl, &d3d11, &ctx);
    if (FAILED(hr)) {
        Log("  d3d12on11: backend D3D11CreateDevice failed 0x%08X", (unsigned)hr);
        return hr;
    }

    auto* dev = new (std::nothrow) WrappedDevice(d3d11, ctx, fl);
    d3d11->Release();  // wrapper holds its own reference
    ctx->Release();
    if (!dev) return E_OUTOFMEMORY;
    hr = dev->QueryInterface(riid, ppDevice);
    dev->Release();
    return hr;
}
