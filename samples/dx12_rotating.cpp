// dx12_rotating: spinning coloured cube on D3D12, sweep FL 12_0 / 12_1 / 12_2 on both
// the hardware adapter and WARP, logging exactly how far each configuration gets:
// device creation, root signature/PSO, first frames, Present, device-removed reason.
//
// The frame loop uses the three corrections that dx12_stress proved necessary:
//   COMMON->RENDER_TARGET->PRESENT barriers, IASetPrimitiveTopology, GetCurrentBackBufferIndex.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdarg>
#include <cstdint>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
using namespace DirectX;

static FILE* g_log = nullptr;
static void Logf(const char* fmt, ...) {
    if (!g_log) return;
    va_list a; va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    fputc('\n', g_log);
    fflush(g_log);
    va_end(a);
}

static const char* kVS = R"(
cbuffer Root : register(b0) { float4x4 mvp; };
struct VIn { float3 pos : POSITION; float4 col : COLOR; };
struct VOut { float4 pos : SV_POSITION; float4 col : COLOR; };
VOut main(VIn i) {
    VOut o;
    o.pos = mul(float4(i.pos, 1.0), mvp);
    o.col = i.col;
    return o;
}
)";
static const char* kPS = R"(
struct VOut { float4 pos : SV_POSITION; float4 col : COLOR; };
float4 main(VOut i) : SV_Target { return i.col; }
)";

struct Vertex { XMFLOAT3 pos; XMFLOAT4 col; };

static const Vertex kCubeVerts[] = {
    { {-1,-1,-1}, {1,0,0,1} }, { { 1,-1,-1}, {0,1,0,1} },
    { { 1, 1,-1}, {0,0,1,1} }, { {-1, 1,-1}, {1,1,0,1} },
    { {-1,-1, 1}, {1,0,1,1} }, { { 1,-1, 1}, {0,1,1,1} },
    { { 1, 1, 1}, {1,1,1,1} }, { {-1, 1, 1}, {0.6,0.3,0.9,1} },
};
static const WORD kCubeIdx[] = {
    0,1,2, 0,2,3,  4,5,6, 4,6,7,  0,4,5, 0,5,1,
    2,6,7, 2,7,3,  0,7,4, 0,4,3,  1,5,6, 1,6,2,
};

static const wchar_t* FLName(UINT fl) {
    switch (fl) {
    case D3D_FEATURE_LEVEL_12_2: return L"12_2";
    case D3D_FEATURE_LEVEL_12_1: return L"12_1";
    case D3D_FEATURE_LEVEL_12_0: return L"12_0";
    case D3D_FEATURE_LEVEL_11_1: return L"11_1";
    case D3D_FEATURE_LEVEL_11_0: return L"11_0";
    default: return L"?";
    }
}

static void RunTest(bool warp, D3D_FEATURE_LEVEL fl, HINSTANCE hInst, int* outDevices,
                    int* outWorked) {
    Logf("\n=== %s FL %ls ===", warp ? "WARP" : "HARDWARE", FLName((UINT)fl));

    ComPtr<IDXGIFactory4> factory;
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { Logf("  factory: hr=0x%08X", (unsigned)hr); return; }

    ComPtr<IDXGIAdapter> adapter;
    if (warp) {
        hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
        if (FAILED(hr)) { Logf("  EnumWarpAdapter: hr=0x%08X", (unsigned)hr); return; }
    } else {
        ComPtr<IDXGIAdapter1> a1;
        for (UINT i = 0; factory->EnumAdapters1(i, &a1) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 d = {};
            a1->GetDesc1(&d);
            if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) { a1.Reset(); continue; }
            a1.As(&adapter);
            break;
        }
        if (!adapter) { Logf("  no hardware adapter"); return; }
    }

    ComPtr<ID3D12Device> dev;
    hr = D3D12CreateDevice(adapter.Get(), fl, IID_PPV_ARGS(&dev));
    Logf("  D3D12CreateDevice: hr=0x%08X %s", (unsigned)hr, SUCCEEDED(hr) ? "OK" : "FAIL");
    if (FAILED(hr)) return;
    ++*outDevices;

    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT };
    ComPtr<ID3D12CommandQueue> q;
    hr = dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q));
    if (FAILED(hr)) { Logf("  CreateCommandQueue FAIL 0x%08X", (unsigned)hr); return; }

    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> cl;
    if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&cl)))) {
        Logf("  allocator/list FAIL"); return;
    }
    cl->Close();

    ComPtr<ID3D12Fence> fence;
    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) { Logf("  fence FAIL"); return; }
    HANDLE fev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 fval = 0;

    // window
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = hInst;
    wc.lpszClassName = L"dx12rot";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, L"dx12rot", L"dx12_rotating", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100, 640 + 16, 480 + 39, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) { Logf("  window FAIL"); return; }

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = 640; sd.Height = 480;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> sc1;
    hr = factory->CreateSwapChainForHwnd(q.Get(), hwnd, &sd, nullptr, nullptr, &sc1);
    if (FAILED(hr)) { Logf("  CreateSwapChain FAIL 0x%08X", (unsigned)hr); DestroyWindow(hwnd); return; }
    ComPtr<IDXGISwapChain3> sc;
    sc1.As(&sc);

    // RTVs
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap)))) { Logf("  rtv heap FAIL"); DestroyWindow(hwnd); return; }
    UINT rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
    ComPtr<ID3D12Resource> rt[2];
    for (UINT i = 0; i < 2; ++i) {
        if (FAILED(sc->GetBuffer(i, IID_PPV_ARGS(&rt[i])))) { Logf("  GetBuffer FAIL"); DestroyWindow(hwnd); return; }
        dev->CreateRenderTargetView(rt[i].Get(), nullptr, h);
        h.ptr += rtvInc;
    }

    // root signature with 16 root constants (one 4x4 matrix, b0)
    ComPtr<ID3D12RootSignature> root;
    {
        D3D12_ROOT_PARAMETER rp = {};
        rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rp.Constants.ShaderRegister = 0;
        rp.Constants.RegisterSpace = 0;
        rp.Constants.Num32BitValues = 16;
        rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.NumParameters = 1;
        rsd.pParameters = &rp;
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> blob;
        hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr);
        if (FAILED(hr)) { Logf("  SerializeRS FAIL 0x%08X", (unsigned)hr); DestroyWindow(hwnd); return; }
        hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
        if (FAILED(hr)) { Logf("  CreateRootSignature FAIL 0x%08X", (unsigned)hr); DestroyWindow(hwnd); return; }
    }

    // shaders + PSO
    ComPtr<ID3DBlob> vsb, psb, err;
    if (FAILED(D3DCompile(kVS, strlen(kVS), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsb, &err)) ||
        FAILED(D3DCompile(kPS, strlen(kPS), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &psb, &err))) {
        Logf("  shader compile FAIL"); DestroyWindow(hwnd); return;
    }
    ComPtr<ID3D12PipelineState> pso;
    {
        D3D12_INPUT_ELEMENT_DESC ied[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = root.Get();
        pd.VS = { vsb->GetBufferPointer(), vsb->GetBufferSize() };
        pd.PS = { psb->GetBufferPointer(), psb->GetBufferSize() };
        pd.InputLayout = { ied, 2 };
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        hr = dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso));
        if (FAILED(hr)) { Logf("  CreatePSO FAIL 0x%08X", (unsigned)hr); DestroyWindow(hwnd); return; }
    }

    // vertex / index upload buffers
    auto MakeUpload = [&](const void* data, UINT bytes) -> ComPtr<ID3D12Resource> {
        D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_UPLOAD };
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = bytes; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> r;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
        void* p = nullptr;
        D3D12_RANGE range = { 0, (SIZE_T)bytes };
        r->Map(0, nullptr, &p);  // write-only
        memcpy(p, data, bytes);
        r->Unmap(0, nullptr);
        return r;
    };
    ComPtr<ID3D12Resource> vb = MakeUpload(kCubeVerts, sizeof(kCubeVerts));
    ComPtr<ID3D12Resource> ib = MakeUpload(kCubeIdx, sizeof(kCubeIdx));
    if (!vb || !ib) { Logf("  VB/IB upload FAIL"); DestroyWindow(hwnd); return; }

    D3D12_VERTEX_BUFFER_VIEW vbv = { vb->GetGPUVirtualAddress(), sizeof(kCubeVerts), sizeof(Vertex) };
    D3D12_INDEX_BUFFER_VIEW ibv = { ib->GetGPUVirtualAddress(), sizeof(kCubeIdx), DXGI_FORMAT_R16_UINT };

    // burn
    const DWORD start = GetTickCount();
    DWORD last = start;
    UINT frames = 0, total = 0;
    double t0 = 0;
    LARGE_INTEGER qpf, qp0;
    QueryPerformanceFrequency(&qpf);
    QueryPerformanceCounter(&qp0);
    bool dead = false;

    while (true) {
        if (GetTickCount64() - start >= 3000) break;  // 3 seconds per config

        const float t = (float)((GetTickCount64() - start) / 1000.0);
        XMMATRIX mvp = XMMatrixRotationY(t * 1.5f) * XMMatrixRotationX(t * 0.9f) *
                       XMMatrixTranslation(0, 0, 4.0f) *
                       XMMatrixPerspectiveFovLH(XM_PIDIV4, 640.0f / 480.0f, 0.1f, 100.0f);

        // wait for the previous frame before resetting the allocator
        fval++;
        q->Signal(fence.Get(), fval);
        if (fence->GetCompletedValue() < fval) {
            fence->SetEventOnCompletion(fval, fev);
            if (WaitForSingleObject(fev, 3000) != WAIT_OBJECT_0) { Logf("  GPU wait TIMEOUT"); dead = true; break; }
        }

        alloc->Reset();
        cl->Reset(alloc.Get(), pso.Get());

        UINT idx = sc->GetCurrentBackBufferIndex();
        D3D12_CPU_DESCRIPTOR_HANDLE rtvH = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        rtvH.ptr += idx * rtvInc;

        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = rt[idx].Get();
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        cl->ResourceBarrier(1, &b);

        const float clear[4] = { 0.03f, 0.04f, 0.08f, 1.0f };
        cl->ClearRenderTargetView(rtvH, clear, 0, nullptr);

        D3D12_VIEWPORT vp = { 0, 0, 640, 480, 0, 1 };
        D3D12_RECT rect = { 0, 0, 640, 480 };
        cl->RSSetViewports(1, &vp);
        cl->RSSetScissorRects(1, &rect);
        cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cl->SetGraphicsRootSignature(root.Get());
        cl->SetPipelineState(pso.Get());
        cl->SetGraphicsRoot32BitConstants(0, 16, &mvp, 0);
        cl->IASetVertexBuffers(0, 1, &vbv);
        cl->IASetIndexBuffer(&ibv);
        cl->OMSetRenderTargets(1, &rtvH, FALSE, nullptr);
        cl->DrawIndexedInstanced(36, 1, 0, 0, 0);

        b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        cl->ResourceBarrier(1, &b);

        cl->Close();
        ID3D12CommandList* lists[] = { cl.Get() };
        q->ExecuteCommandLists(1, lists);
        hr = sc->Present(1, 0);
        if (FAILED(hr)) {
            HRESULT rr = dev->GetDeviceRemovedReason();
            Logf("  Present FAIL hr=0x%08X (removed=0x%08X) at frame %u", (unsigned)hr, (unsigned)rr, frames);
            dead = true;
            break;
        }
        ++frames; ++total;
        if (GetTickCount() - last >= 1000) {
            Logf("  fps=%.1f (frames=%u)", frames * 1000.0 / (GetTickCount() - last), frames);
            frames = 0; last = GetTickCount();
        }
    }

    LARGE_INTEGER qp1; QueryPerformanceCounter(&qp1);
    double secs = (double)(qp1.QuadPart - qp0.QuadPart) / (double)qpf.QuadPart;
    if (total > 0) {
        Logf("  RESULT: %u frames in %.2fs (%.1f fps) %s", total, secs, total / (secs > 0 ? secs : 1),
             dead ? "→ DIED" : "→ survived");
    } else {
        Logf("  RESULT: no frames %s", dead ? "→ DIED" : "");
    }
    if (!dead) ++*outWorked;

    DestroyWindow(hwnd);
    CloseHandle(fev);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    wchar_t* dot = wcsrchr(exePath, L'.');
    if (dot) wcscpy_s(dot, MAX_PATH - (dot - exePath), L".log");
    else wcscat_s(exePath, L".log");
    _wfopen_s(&g_log, exePath, L"w");
    Logf("=== dx12_rotating: cube sweep over FL 12.0/12.1/12.2 (hw + WARP) ===");

    int devices = 0, worked = 0;
    const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1,
                                      D3D_FEATURE_LEVEL_12_0 };
    for (D3D_FEATURE_LEVEL fl : fls) RunTest(false, fl, hInst, &devices, &worked);
    for (D3D_FEATURE_LEVEL fl : fls) RunTest(true, fl, hInst, &devices, &worked);

    Logf("\n=== summary: %d device(s) created, %d config(s) survived 3s ===", devices, worked);
    fclose(g_log);
    return 0;
}
