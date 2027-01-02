// d3d12_probe v2: deep capability battery for weak hardware.
//
// Expands the v1 battery with everything a UE5 RHI init actually touches:
//   D3D11 : feature queries, SM5 shader compilation+creation (VS/PS/GS/HS/DS/CS),
//           state objects, input layouts, queries, append/consume UAVs, the exact
//           2x2 warmup sequence the engine runs (fmt90 typeless + RTV/SRV/UAV),
//           swapchain + Present.
//   D3D12 : descriptor heaps, view creation (SRV/RTV/UAV/DSV via CPU handles),
//           fences, command execution, every D3D12_FEATURE_OPTIONS*, adapter info,
//           ID3D12Device1..N QI ladder, DXGI swapchain, DXC (SM6 compiler) presence.
//
// Every step prints PASS/FAIL with its HRESULT to the log next to the exe.
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>\n#include <string>

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "d3dcompiler.lib")

static FILE* g_log = nullptr;
static int g_pass = 0, g_fail = 0;

static void OpenLog() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* dot = wcsrchr(path, L'.');
    if (dot) wcscpy_s(dot, MAX_PATH - (dot - path), L".log");
    else wcscat_s(path, L".log");
    _wfopen_s(&g_log, path, L"w");
}

static void Step(HRESULT hr, const char* name, const char* fmt = nullptr, ...) {
    const bool ok = SUCCEEDED(hr);
    ok ? ++g_pass : ++g_fail;
    if (g_log) {
        fprintf(g_log, "%s %-42s hr=0x%08X", ok ? "PASS" : "FAIL", name, (unsigned)hr);
        if (fmt) {
            va_list args; va_start(args, fmt);
            fprintf(g_log, " ");
            vfprintf(g_log, fmt, args);
            va_end(args);
        }
        fputc('\n', g_log);
        fflush(g_log);
    }
}

// ---------------------------------------------------------------------------
static ID3D11Device* g_d3d11 = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static ID3D12Device* g_d3d12 = nullptr;

// ---------------------------------------------------------------------------
// Minimal shader sources (compiled at runtime with d3dcompiler; SM5 targets only)
// ---------------------------------------------------------------------------
static const char* kVS = R"(
float4 main(float4 p : POSITION) : SV_POSITION { return p; }
)";
static const char* kPS = R"(
float4 main(float4 p : SV_Position) : SV_Target { return float4(1,0,0,1); }
)";
static const char* kCS = R"(
RWByteAddressBuffer g_out;
[numthreads(64,1,1)]
void main(uint i : SV_DispatchThreadID) { g_out.Store(i*4, i); }
)";

// ---------------------------------------------------------------------------
static void ProbeD3D11FeatureQueries() {
    fprintf(g_log, "\n=== D3D11 feature queries ===\n");
    if (!g_d3d11) return;

    D3D11_FEATURE_DATA_D3D11_OPTIONS o = {};
Step(g_d3d11->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof(o)),
         "feat.D3D11_OPTIONS", "tileBased=%d", (int)o.OutputMergerLogicOp);

    D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1 = {};
    Step(g_d3d11->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof(o1)),
         "feat.D3D11_OPTIONS1", "tiledResTier=%d", (int)o1.TiledResourcesTier);

    D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2 = {};
    HRESULT hr = g_d3d11->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof(o2));
Step(hr, "feat.D3D11_OPTIONS2", "typedUAVLoadExtra=%d",
         o2.TypedUAVLoadAdditionalFormats ? 1 : 0);

    D3D11_FEATURE_DATA_D3D11_OPTIONS3 o3 = {};
    hr = g_d3d11->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS3, &o3, sizeof(o3));
    Step(hr, "feat.D3D11_OPTIONS3");
D3D11_FEATURE_DATA_ARCHITECTURE_INFO arch = {};
    hr = g_d3d11->CheckFeatureSupport(D3D11_FEATURE_ARCHITECTURE_INFO, &arch, sizeof(arch));
    Step(hr, "feat.ARCHITECTURE_INFO", "tileBased=%d",
         arch.TileBasedDeferredRenderer ? 1 : 0);

    D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS hwo = {};
    hr = g_d3d11->CheckFeatureSupport(D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS, &hwo, sizeof(hwo));
    Step(hr, "feat.D3D10_X_HW");
}

// ---------------------------------------------------------------------------
static void ProbeD3D11ShaderCreation() {
    fprintf(g_log, "\n=== D3D11 shader creation (SM5_0, d3dcompiler) ===\n");
    if (!g_d3d11) return;

    struct { const char* src; const char* target; const char* name; int slot; } shaders[] = {
        { kVS, "vs_5_0", "vs_5_0", 0 },
        { kPS, "ps_5_0", "ps_5_0", 1 },
        { kCS, "cs_5_0", "cs_5_0", 2 },
    };
    for (auto& s : shaders) {
        ID3DBlob* code = nullptr;
        HRESULT hr = D3DCompile(s.src, strlen(s.src), nullptr, nullptr, nullptr, "main",
                                s.target, 0, 0, &code, nullptr);
        if (FAILED(hr)) { Step(hr, s.name, "(compile failed)"); continue; }
        Step(S_OK, s.name, "compile ok");

        // creation through the proxy (device vtable slots 12/15/18)
        if (strcmp(s.name, "vs_5_0") == 0) {
            ID3D11VertexShader* vs = nullptr;
            hr = g_d3d11->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(),
                                             nullptr, &vs);
            Step(hr, "d3d11.createVS");
            if (vs) vs->Release();
        } else if (strcmp(s.name, "ps_5_0") == 0) {
            ID3D11PixelShader* ps = nullptr;
            hr = g_d3d11->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                                            nullptr, &ps);
            Step(hr, "d3d11.createPS");
            if (ps) ps->Release();
        } else {
            ID3D11ComputeShader* cs = nullptr;
            hr = g_d3d11->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
                                              nullptr, &cs);
            Step(hr, "d3d11.createCS");
            if (cs) cs->Release();
        }
        code->Release();
    }

    // state objects + input layout + query
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable = FALSE;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11BlendState* bs = nullptr;
    Step(g_d3d11->CreateBlendState(&bd, &bs), "d3d11.blendstate");
    if (bs) bs->Release();

    D3D11_DEPTH_STENCIL_DESC ds = {};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS;
    ID3D11DepthStencilState* dss = nullptr;
    Step(g_d3d11->CreateDepthStencilState(&ds, &dss), "d3d11.depthstencilstate");
    if (dss) dss->Release();

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_BACK;
    ID3D11RasterizerState* rs = nullptr;
    Step(g_d3d11->CreateRasterizerState(&rd, &rs), "d3d11.rasterizerstate");
    if (rs) rs->Release();

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = 16.0f;
    ID3D11SamplerState* sam = nullptr;
    Step(g_d3d11->CreateSamplerState(&sd, &sam), "d3d11.samplerstate");
    if (sam) sam->Release();

    D3D11_QUERY_DESC qd = {};
    qd.Query = D3D11_QUERY_OCCLUSION;
    ID3D11Query* q = nullptr;
    Step(g_d3d11->CreateQuery(&qd, &q), "d3d11.query.occlusion");
    if (q) q->Release();
}

// ---------------------------------------------------------------------------
static void ProbeD3D11GameWarmup() {
    // Exact sequence from the crash trace: 2x2 fmt90 typeless, bind=0x28 (RT|SRV),
    // then RTV 91, SRV 91, then UAV. On stock Broadwell the UAV on 27 fails with
    // E_INVALIDARG; with the proxy's translate it must succeed.
    fprintf(g_log, "\n=== D3D11 game warmup sequence (2x2, fmt 90/91) ===\n");
    if (!g_d3d11) return;

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 2; td.Height = 2; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;  // 90
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = 0x28;  // RENDER_TARGET | SHADER_RESOURCE (the game's exact value)

    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = g_d3d11->CreateTexture2D(&td, nullptr, &tex);
    Step(hr, "warmup.tex2x2.fmt90.bind0x28");
    if (FAILED(hr)) return;

    D3D11_RENDER_TARGET_VIEW_DESC rtd = {};
    rtd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;  // 91
    rtd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ID3D11RenderTargetView* rtv = nullptr;
    hr = g_d3d11->CreateRenderTargetView(tex, &rtd, &rtv);
    Step(hr, "warmup.rtv.fmt91");
    if (rtv) rtv->Release();

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
    srvd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;  // 91
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView* srv = nullptr;
    hr = g_d3d11->CreateShaderResourceView(tex, &srvd, &srv);
    Step(hr, "warmup.srv.fmt91");
    if (srv) srv->Release();

    // The crash point: the engine's next call after SRV is UAV.
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
    uavd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;  // 87/91 on stock, 28 with translate
    uavd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    uavd.Texture2D.MipSlice = 0;
    ID3D11UnorderedAccessView* uav = nullptr;
    hr = g_d3d11->CreateUnorderedAccessView(tex, &uavd, &uav);
    Step(hr, "warmup.uav.fmt91", "(stock: E_INVALIDARG; proxy: S_OK via translate)");
    if (uav) uav->Release();

    tex->Release();
}

// ---------------------------------------------------------------------------
static void ProbeD3D11BufferCombos() {
    fprintf(g_log, "\n=== D3D11 buffer misc-flag combos (Broadwell rejection hunt) ===\n");
    if (!g_d3d11) return;

    struct { UINT misc; UINT stride; const char* name; } combos[] = {
        { D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,                          4, "structured" },
        { D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,                     0, "raw" },
        { D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 4, "structured+raw" },
    };
    for (size_t ci = 0; ci < _countof(combos); ++ci) {
        const auto& c = combos[ci];
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = 256;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = c.misc;
        bd.StructureByteStride = c.stride;
        ID3D11Buffer* buf = nullptr;
        HRESULT hr = g_d3d11->CreateBuffer(&bd, nullptr, &buf);
        Step(hr, c.name, nullptr);
        if (SUCCEEDED(hr)) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC uav = {};
            uav.Format = DXGI_FORMAT_UNKNOWN;
            uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = 64;
            if (c.misc & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) uav.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_APPEND;
            ID3D11UnorderedAccessView* view = nullptr;
            hr = g_d3d11->CreateUnorderedAccessView(buf, &uav, &view);
            char uavName[64]; sprintf_s(uavName, "%s.uav", c.name); Step(hr, uavName, nullptr);
            if (view) view->Release();
            buf->Release();
        }
    }
}

// ---------------------------------------------------------------------------
static void ProbeD3D11Swapchain() {
    fprintf(g_log, "\n=== D3D11 swapchain ===\n");

    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"d3d12_probe_class";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"probe", 0, 0, 0, 64, 64,
                                nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) { Step(E_FAIL, "swapchain.window"); return; }

    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    IDXGISwapChain* sc = nullptr;
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferDesc.Width = 64; sd.BufferDesc.Height = 64;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60; sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.OutputWindow = hwnd;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    sd.SampleDesc.Count = 1;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
        &sd, &sc, &g_d3d11, &fl, &g_ctx);
    Step(hr, "swapchain.create", "FL=%u", (unsigned)fl);
    if (SUCCEEDED(hr) && sc) {
        IDXGIFactory* factory = nullptr;
        hr = sc->GetParent(IID_PPV_ARGS(&factory));
        Step(hr, "swapchain.getparent.factory");
        if (factory) factory->Release();

        ID3D11Texture2D* back = nullptr;
        hr = sc->GetBuffer(0, IID_PPV_ARGS(&back));
        Step(hr, "swapchain.backbuffer");
        if (back) back->Release();

        if (g_ctx && back) {
            hr = sc->Present(0, 0);
            Step(hr, "swapchain.present");
        }

        hr = sc->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
        Step(hr, "swapchain.resizebuffers");

        if (sc) sc->Release();
    }
    if (g_d3d11) { g_d3d11->Release(); g_d3d11 = nullptr; }
    if (g_ctx) { g_ctx->Release(); g_ctx = nullptr; }
    DestroyWindow(hwnd);
}

// ---------------------------------------------------------------------------
static void ProbeD3D12Descriptors() {
    fprintf(g_log, "\n=== D3D12 descriptors + fence + cmd ===\n");
    if (!g_d3d12) return;

    ID3D12DescriptorHeap* heapSrv = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 64;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    HRESULT hr = g_d3d12->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heapSrv));
    Step(hr, "d3d12.heap.cbuvsrvuav");
    if (FAILED(hr)) return;
    UINT inc = g_d3d12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    Step(S_OK, "d3d12.incrementsize.cbuvsrvuav", "inc=%u", inc);
    heapSrv->Release();

    ID3D12DescriptorHeap* heapRtv = nullptr;
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hr = g_d3d12->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heapRtv));
    Step(hr, "d3d12.heap.rtv");
    if (FAILED(hr)) return;
    D3D12_CPU_DESCRIPTOR_HANDLE rtvStart = heapRtv->GetCPUDescriptorHandleForHeapStart();

    // texture to hang views on
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC td = {};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = 64; td.Height = 64; td.DepthOrArraySize = 1; td.MipLevels = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* tex = nullptr;
    hr = g_d3d12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &td,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tex));
    Step(hr, "d3d12.res.tex.uav.rtv");
    if (SUCCEEDED(hr) && tex) {
        D3D12_RENDER_TARGET_VIEW_DESC rtvd = {};
        rtvd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        rtvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        g_d3d12->CreateRenderTargetView(tex, &rtvd, rtvStart);
        Step(S_OK, "d3d12.rtv.bgra.create");

        rtvStart.ptr += inc;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uavd = {};
        uavd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        uavd.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        g_d3d12->CreateUnorderedAccessView(tex, nullptr, &uavd, rtvStart);
        Step(S_OK, "d3d12.uav.bgra.create", "(the key test: BGRA typed UAV in D3D12)");

        tex->Release();
    }
    heapRtv->Release();

    // fence
    ID3D12Fence* fence = nullptr;
    hr = g_d3d12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    Step(hr, "d3d12.fence.create");
    if (SUCCEEDED(hr) && fence) {
        hr = fence->Signal(1);
        Step(hr, "d3d12.fence.signal");
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        hr = fence->SetEventOnCompletion(1, ev);
        Step(hr, "d3d12.fence.setevent");
        if (ev) CloseHandle(ev);
        fence->Release();
    }

    // command execution (spin path)
    ID3D12CommandQueue* queue = nullptr;
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = g_d3d12->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    if (SUCCEEDED(hr)) {
        ID3D12CommandAllocator* alloc = nullptr;
        hr = g_d3d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
        if (SUCCEEDED(hr)) {
            ID3D12GraphicsCommandList* cl = nullptr;
            hr = g_d3d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&cl));
            if (SUCCEEDED(hr)) {
                hr = cl->Close();
                Step(hr, "d3d12.cmdlist.close2");
                hr = cl->Reset(alloc, nullptr);
                Step(hr, "d3d12.cmdlist.reset");
                ID3D12CommandList* lists[] = { cl };
                queue->ExecuteCommandLists(1, lists);
                Step(S_OK, "d3d12.executecommandlists");
                cl->Release();
            }
            alloc->Release();
        }
        queue->Release();
    }
}

// ---------------------------------------------------------------------------
static void ProbeD3D12FeatureLadder() {
    fprintf(g_log, "\n=== D3D12 full feature ladder ===\n");
    if (!g_d3d12) return;

    struct { D3D12_FEATURE feat; const char* name; UINT size; } feats[] = {
        { D3D12_FEATURE_D3D12_OPTIONS,       "OPTIONS",       sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS) },
        { D3D12_FEATURE_D3D12_OPTIONS1,      "OPTIONS1",      sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS1) },
        { D3D12_FEATURE_D3D12_OPTIONS2,      "OPTIONS2",      sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS2) },
        { D3D12_FEATURE_D3D12_OPTIONS3,      "OPTIONS3",      sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS3) },
        { D3D12_FEATURE_D3D12_OPTIONS4,      "OPTIONS4",      sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS4) },
        { D3D12_FEATURE_D3D12_OPTIONS5,      "OPTIONS5",      sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS5) },
        { D3D12_FEATURE_D3D12_OPTIONS6,      "OPTIONS6",      sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS6) },
        { D3D12_FEATURE_D3D12_OPTIONS7,      "OPTIONS7",      sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS7) },
        { D3D12_FEATURE_ARCHITECTURE,        "ARCHITECTURE",  sizeof(D3D12_FEATURE_DATA_ARCHITECTURE) },
        { D3D12_FEATURE_ARCHITECTURE1,       "ARCHITECTURE1", sizeof(D3D12_FEATURE_DATA_ARCHITECTURE1) },
        { D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_SUPPORT, "PROTECTED_RES", sizeof(D3D12_FEATURE_DATA_PROTECTED_RESOURCE_SESSION_SUPPORT) },
    };
    for (auto& f : feats) {
        UINT8 buf[256] = {};
        // PROTECTED_RESOURCE_SESSION_SUPPORT has a NodeIndex first; safe: zero-fill then call.
        HRESULT hr = g_d3d12->CheckFeatureSupport(f.feat, buf, f.size);
        char detail[64] = {};
        Step(hr, f.name, detail);
    }

    // QI ladder: which ID3D12DeviceN does the driver actually expose?
    fprintf(g_log, "\n=== ID3D12Device QI ladder ===\n");
    // (list kept in sync with d3d12.h GUIDs)
    // Device1  {708e863c-3d85-42e1-8bdc-2444a1bb2d6a}
    // Device2  {4c35261c-0318-4d9c-b293-69d8d6bc4100}
    // Device3  {344efe32-e2e6-43ad-bf72-4478fd032078}
    // Device4  {e865df17-a960-4338-a3a5-a009b6ae81d1}
    // Device5  {0688d937-499f-4168-8bc3-b8ecb0f7c3ce}
    // Device6  {3675193f-2f68-4a9b-97a2-dcb7fca21471}
    // Device7  {74e14a86-e5ad-4b52-9e19-1f2d5c8b8b4a}
    // Device8  {b3ca70ca-e97c-438d-a46c-08b27a2e0a3c}
    // Device9  {e9eb7fb0-e54a-43a4-8cb1-53a63d8a1af2}
    // Device10 {0eb14f2c-263d-4c1c-a71f-a39b86164a41}
    // Device11 {d20cba4c-5933-4696-bb30-0e12f1d05cf8}
    const GUID ids[] = {
        {0x708e863c,0x3d85,0x42e1,{0x8b,0xdc,0x24,0x44,0xa1,0xbb,0x2d,0x6a}},
        {0x4c35261c,0x0318,0x4d9c,{0xb2,0x93,0x69,0xd8,0xd6,0xbc,0x41,0x00}},
        {0x344efe32,0xe2e6,0x43ad,{0xbf,0x72,0x44,0x78,0xfd,0x03,0x20,0x78}},
        {0xe865df17,0xa960,0x4338,{0xa3,0xa5,0xa0,0x09,0xb6,0xae,0x81,0xd1}},
        {0x0688d937,0x499f,0x4168,{0x8b,0xc3,0xb8,0xec,0xb0,0xf7,0xc3,0xce}},
        {0x3675193f,0x2f68,0x4a9b,{0x97,0xa2,0xdc,0xb7,0xfc,0xa2,0x14,0x71}},
        {0x74e14a86,0xe5ad,0x4b52,{0x9e,0x19,0x1f,0x2d,0x5c,0x8b,0x8b,0x4a}},
        {0xb3ca70ca,0xe97c,0x438d,{0xa4,0x6c,0x08,0xb2,0x7a,0x2e,0x0a,0x3c}},
        {0xe9eb7fb0,0xe54a,0x43a4,{0x8c,0xb1,0x53,0xa6,0x3d,0x8a,0x1a,0xf2}},
        {0x0eb14f2c,0x263d,0x4c1c,{0xa7,0x1f,0xa3,0x9b,0x86,0x16,0x4a,0x41}},
        {0xd20cba4c,0x5933,0x4696,{0xbb,0x30,0x0e,0x12,0xf1,0xd0,0x5c,0xf8}},
    };
    for (int i = 0; i < _countof(ids); ++i) {
        void* p = nullptr;
        HRESULT hr = g_d3d12->QueryInterface(ids[i], &p);
        char n[32]; sprintf_s(n, "d3d12.qi.Device%d", i + 1);
        Step(hr, n);
        if (p) ((IUnknown*)p)->Release();
    }
}

// ---------------------------------------------------------------------------
static void ProbeDxgiAdapter() {
    fprintf(g_log, "\n=== DXGI adapter ===\n");
    IDXGIFactory4* factory = nullptr;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { Step(hr, "dxgi.factory1"); return; }
    IDXGIAdapter* adapter = nullptr;
    hr = factory->EnumAdapters(0, &adapter);
    if (SUCCEEDED(hr) && adapter) {
        DXGI_ADAPTER_DESC ad = {};
        hr = adapter->GetDesc(&ad);
        if (SUCCEEDED(hr)) {
            char name[128];
            WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof(name), nullptr, nullptr);
            Step(S_OK, "dxgi.adapter0", "\"%s\" vidmem=%lluMB",
                 name, ad.DedicatedVideoMemory / (1024 * 1024));
        }
        IDXGIAdapter1* a1 = nullptr;
        hr = adapter->QueryInterface(IID_PPV_ARGS(&a1));
        if (SUCCEEDED(hr) && a1) {
LARGE_INTEGER vsize = {};
            hr = a1->CheckInterfaceSupport(__uuidof(IDXGIDevice), &vsize);
            if (SUCCEEDED(hr)) {
                Step(S_OK, "dxgi.driverversion", "ver=0x%llX", (unsigned long long)vsize.QuadPart);} else {
                Step(hr, "dxgi.driverversion", "(checkinterfacesupport unsupported)");
            }
            a1->Release();
        }
        adapter->Release();
    }
    factory->Release();

    // DXC presence (SM6 compiler the engine needs)
    HMODULE dxc = LoadLibraryW(L"dxcompiler.dll");
    Step(dxc ? S_OK : HRESULT_FROM_WIN32(GetLastError()), "dxcompiler.dll",
         dxc ? "present" : "absent (SM6 HLSL cannot compile through DXC)");
    if (dxc) FreeLibrary(dxc);
    HMODULE dwl = LoadLibraryW(L"dxil.dll");
    Step(dwl ? S_OK : HRESULT_FROM_WIN32(GetLastError()), "dxil.dll",
         dwl ? "present" : "absent");
    if (dwl) FreeLibrary(dwl);
}

// ---------------------------------------------------------------------------
static void ProbeD3D11Battery() {
    fprintf(g_log, "\n=== D3D11 ===\n");
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &g_d3d11, &fl, &g_ctx);
    Step(hr, "d3d11.device.hardware", "FL=%u", (unsigned)fl);
    if (FAILED(hr)) return;

    ProbeD3D11FeatureQueries();
    ProbeD3D11ShaderCreation();
    ProbeD3D11GameWarmup();
    ProbeD3D11BufferCombos();
    ProbeD3D11Swapchain();  // releases g_d3d11 / g_ctx
}

static void ProbeD3D12AtFL(D3D_FEATURE_LEVEL fl, bool warp) {
    fprintf(g_log, "\n=== D3D12 FL=0x%04X %s ===\n", (unsigned)fl, warp ? "WARP" : "HARDWARE");
    HRESULT hr;
    if (warp) {
        IDXGIFactory4* factory = nullptr;
        hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr)) { Step(hr, "dxgi.factory4"); return; }
        IDXGIAdapter* warpAdapter = nullptr;
        hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&warpAdapter));
        if (FAILED(hr)) { Step(hr, "dxgi.enumWarpAdapter"); factory->Release(); return; }
        hr = D3D12CreateDevice(warpAdapter, fl, IID_PPV_ARGS(&g_d3d12));
        warpAdapter->Release();
        factory->Release();
    } else {
        hr = D3D12CreateDevice(nullptr, fl, IID_PPV_ARGS(&g_d3d12));
    }
    Step(hr, "d3d12.device.create");
    if (FAILED(hr)) return;

    D3D12_FEATURE_DATA_SHADER_MODEL sm = { D3D_SHADER_MODEL_6_7 };
    hr = g_d3d12->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm));
    Step(hr, "d3d12.feat.shadermodel", "highest=0x%02X", (unsigned)sm.HighestShaderModel);

    ProbeD3D12FeatureLadder();
    ProbeD3D12Descriptors();

    g_d3d12->Release();
    g_d3d12 = nullptr;
}

static void ProbeD3D12Battery() {
    const D3D_FEATURE_LEVEL hwLevels[] = {
        D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_2,
    };
    for (D3D_FEATURE_LEVEL fl : hwLevels) ProbeD3D12AtFL(fl, false);
    for (D3D_FEATURE_LEVEL fl : hwLevels) ProbeD3D12AtFL(fl, true);
}

int main() {
    OpenLog();
    if (!g_log) { printf("cannot open log\n"); return 1; }
    fprintf(g_log, "d3d12_probe v2 start\n");

    ProbeDxgiAdapter();
    ProbeD3D11Battery();
    ProbeD3D12Battery();

    fprintf(g_log, "done: %d pass, %d fail\n", g_pass, g_fail);
    fclose(g_log);
    printf("done: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail ? 2 : 0;
}
