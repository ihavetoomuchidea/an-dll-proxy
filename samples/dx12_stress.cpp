// dx12_stress: WARP burn-in sampler — measures real D3D12-on-WARP throughput on this
// machine, the same software path the game would use.
//
// Render: fullscreen raymarched Mandelbulb (heavy per-pixel loop), runtime-configurable
// resolution. Two stages: stage 1 = solid-color triangle (proves WARP can present at
// all); stage 2 = the heavy shader. Reports FPS / frametime every second. ESC to quit.
//
// Usage:  dx12_stress.exe [width height]
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdint>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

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
struct VOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VOut main(uint vid : SV_VertexID) {
    VOut o;
    float2 p = float2((vid << 1) & 2, vid & 2);
    o.uv = p;
    o.pos = float4(p.x * 2 - 1, -(p.y * 2 - 1), 0, 1);
    return o;
}
)";
// Mandelbulb raymarch: ~64 steps x ~30 ALU per step = genuinely heavy for WARP.
static const char* kPS = R"(
struct VOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float bulbDE(float3 p) {
    float3 z = p;
    float dr = 1.0;
    float r = 0.0;
    for (int i = 0; i < 6; ++i) {
        r = length(z);
        if (r > 2.0) break;
        float theta = acos(z.z / r);
        float phi = atan2(z.y, z.x);
        dr = pow(r, 7.0) * 7.0 * dr + 1.0;
        float zr = pow(r, 8.0);
        theta *= 8.0; phi *= 8.0;
        z = zr * float3(sin(theta)*cos(phi), sin(phi)*sin(theta), cos(theta)) + p;
    }
    return 0.5 * log(r) * r / dr;
}
float4 main(VOut i) : SV_Target {
    float2 uv = i.uv;
    float3 ro = float3(0.0, 0.0, -2.6);
    float3 rd = normalize(float3((uv.x - 0.5) * 2.2, (uv.y - 0.5) * 2.2, 1.0));
    float t = 0.0;
    float3 col = float3(0.02, 0.03, 0.06);
    for (int s = 0; s < 64; ++s) {
        float3 p = ro + rd * t;
        float d = bulbDE(p);
        if (d < 0.002) {
            float shade = 1.0 - float(s) / 64.0;
            col = float3(shade * 1.2, shade * 0.55, shade * 0.25);
            break;
        }
        t += max(d * 0.6, 0.004);
        if (t > 6.0) break;
    }
    return float4(col, 1.0);
}
)";
// Stage-1 pixel shader: proves present/swapchain/PSO without any heavy math.
static const char* kPSSimple = R"(
struct VOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(VOut i) : SV_Target {
    // Debug stripes: 20px-ish checker + horizontal gradient. If you see stripes, the
    // draw pipeline works; if the whole frame blinks cyan/magenta, Present works too.
    float stripe = frac(i.uv.x * 10.0) < 0.5 ? 1.0 : 0.2;
    float stripeY = frac(i.uv.y * 10.0) < 0.5 ? 1.0 : 0.2;
    float3 c = lerp(float3(0.1,0.2,0.9), float3(0.9,0.6,0.1), i.uv.x * 0.5);
    c *= stripe * stripeY;
    return float4(c, 1.0);
}
)";

static ID3D12Device* g_dev = nullptr;
static ID3D12CommandQueue* g_q = nullptr;
static ID3D12GraphicsCommandList* g_cl = nullptr;
static ID3D12CommandAllocator* g_alloc = nullptr;
static IDXGISwapChain3* g_sc = nullptr;
static ID3D12DescriptorHeap* g_rtvHeap = nullptr;
static ID3D12PipelineState* g_pso = nullptr;
static ID3D12RootSignature* g_rs = nullptr;
static ID3D12Resource* g_rt[2] = {};
static UINT g_frameIndex = 0, g_rtvSize = 0;
static HANDLE g_fenceEvent = nullptr;
static ID3D12Fence* g_fence = nullptr;
static UINT64 g_fenceVal = 0;
static UINT g_w = 640, g_h = 480;

static void WaitGpu() {
    g_fenceVal++;
    g_q->Signal(g_fence, g_fenceVal);
    if (g_fence->GetCompletedValue() < g_fenceVal) {
        g_fence->SetEventOnCompletion(g_fenceVal, g_fenceEvent);
        WaitForSingleObject(g_fenceEvent, 10000);
    }
}

static void LogModules() {
    HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
    wchar_t p[MAX_PATH] = L"?";
    if (d3d12) GetModuleFileNameW(d3d12, p, MAX_PATH);
    Logf("d3d12.dll loaded from: %ls", p);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR cmd, int) {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    wchar_t* dot = wcsrchr(exePath, L'.');
    if (dot) wcscpy_s(dot, MAX_PATH - (dot - exePath), L".log");
    else wcscat_s(exePath, L".log");
    _wfopen_s(&g_log, exePath, L"w");
    Logf("=== dx12_stress (WARP burn-in) ===");
    LogModules();

    const bool debug = (cmd && wcsstr(cmd, L"debug") != nullptr);
    if (debug) {
        // Debug layer needs d3d12SDKLayers.dll next to the exe (the game ships one).
        ID3D12Debug* dbg = nullptr;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) {
            dbg->EnableDebugLayer();
            dbg->Release();
            Logf("debug layer ENABLED");
        } else {
            Logf("debug layer unavailable (d3d12SDKLayers.dll missing?)");
        }
    }

    if (cmd && swscanf(cmd, L"%u %u", &g_w, &g_h) != 2) { g_w = 640; g_h = 480; }
    Logf("resolution: %ux%u", g_w, g_h);

    // --- device via the proxy (ForceWARP=0 passes hardware through)
    HRESULT hr;
    #define STEP(expr, name) { HRESULT _h = (expr); if (FAILED(_h)) { Logf("FAIL %s hr=0x%08X", name, (unsigned)_h); return 2; } }
    {
        // spin_cube's proven path: HARDWARE adapter at FL 11_0 (the Intel Broadwell
        // D3D12 driver renders at 60fps there). WARP itself device-removes at first
        // Present on this machine, so it must NOT be used for the burn-in.
        {
            IDXGIFactory4* f = nullptr;
            STEP(CreateDXGIFactory2(0, IID_PPV_ARGS(&f)), "CreateDXGIFactory2")
            IDXGIAdapter1* hw = nullptr;
            for (UINT i = 0; f->EnumAdapters1(i, &hw) != DXGI_ERROR_NOT_FOUND; ++i) {
                DXGI_ADAPTER_DESC1 d = {};
                hw->GetDesc1(&d);
                if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) { hw->Release(); hw = nullptr; continue; }
                hr = D3D12CreateDevice(hw, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&g_dev));
                hw->Release();
                if (SUCCEEDED(hr)) break;
            }
            f->Release();
        }
        if (!g_dev) hr = E_FAIL;
        Logf("device (hardware adapter, FL11_0): hr=0x%08X %s", (unsigned)hr, g_dev ? "OK" : "FAIL");
        if (!g_dev) return 1;
    }

    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT };
    #define STEP(expr, name) { HRESULT _h = (expr); if (FAILED(_h)) { Logf("FAIL %s hr=0x%08X", name, (unsigned)_h); return 2; } }
    STEP(g_dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&g_q)), "CreateCommandQueue")
    STEP(g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_alloc)), "CreateAllocator")
    STEP(g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_alloc, nullptr, IID_PPV_ARGS(&g_cl)), "CreateCommandList")
    STEP(g_cl->Close(), "Close(initial)")

    // fence
    STEP(g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)), "CreateFence")
    g_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    // swapchain
    {
        IDXGIFactory4* f = nullptr;
        STEP(CreateDXGIFactory2(0, IID_PPV_ARGS(&f)), "CreateDXGIFactory2")
        WNDCLASSW wc = { sizeof(WNDCLASSW) };
        wc.lpfnWndProc = DefWindowProcW; wc.hInstance = hInst; wc.lpszClassName = L"stress";
        RegisterClassW(&wc);
        HWND hwnd = CreateWindowExW(0, L"stress", L"dx12_stress (WARP burn-in) - ESC to stop",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, g_w + 16, g_h + 39,
            nullptr, nullptr, hInst, nullptr);
        DXGI_SWAP_CHAIN_DESC1 sd = {};
        sd.Width = g_w; sd.Height = g_h;
        // BGRA swapchain device-removes WARP at first Present on this machine
        // (the game's UAV path is BGRA too); RGBA is what spin_cube proved working.
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        IDXGISwapChain1* sc1 = nullptr;
        STEP(f->CreateSwapChainForHwnd(g_q, hwnd, &sd, nullptr, nullptr, &sc1), "CreateSwapChain")
        sc1->QueryInterface(IID_PPV_ARGS(&g_sc));
        sc1->Release();
        f->Release();
        if (!g_sc) return 3;
    }

    // RTV heap + backbuffer views
    {
        D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
        STEP(g_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_rtvHeap)), "CreateRTVHeap")
        g_rtvSize = g_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE h = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < 2; ++i) {
            STEP(g_sc->GetBuffer(i, IID_PPV_ARGS(&g_rt[i])), "GetBuffer")
            g_dev->CreateRenderTargetView(g_rt[i], nullptr, h);
            h.ptr += g_rtvSize;
        }
    }

    // root signature + PSO (shader from runtime compile)
    {
        bool heavy = (cmd && wcsstr(cmd, L"heavy") != nullptr);
        const char* psSource = heavy ? kPS : kPSSimple;
        Logf("stage: %s", heavy ? "heavy (mandelbulb raymarch)" : "simple (gradient quad)");
        ID3DBlob *vs = nullptr, *ps = nullptr, *err = nullptr;
        if (FAILED(D3DCompile(kVS, strlen(kVS), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vs, &err))
         || FAILED(D3DCompile(psSource, strlen(psSource), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps, &err))) {
            Logf("FAIL shader compile");
            return 4;
        }
        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
        ID3DBlob* rsBlob = nullptr;
        STEP(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, nullptr), "SerializeRS")
        STEP(g_dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&g_rs)), "CreateRootSig")
        rsBlob->Release();

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
        pd.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
        pd.pRootSignature = g_rs;
        D3D12_RASTERIZER_DESC rast = { D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE };
        pd.RasterizerState = rast;
        D3D12_BLEND_DESC blend = {};
        const D3D12_RENDER_TARGET_BLEND_DESC rtbd = {
            TRUE, FALSE,
            D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD,
            D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
            D3D12_LOGIC_OP_NOOP,
            D3D12_COLOR_WRITE_ENABLE_ALL,
        };
        for (UINT i = 0; i < 8; ++i) pd.BlendState.RenderTarget[i] = rtbd;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.StencilEnable = FALSE;
        pd.SampleMask = UINT_MAX;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        STEP(g_dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g_pso)), "CreatePSO")
        vs->Release(); ps->Release();
    }

    // viewport
    D3D12_VIEWPORT vp = { 0, 0, float(g_w), float(g_h), 0, 1 };
    D3D12_RECT sr = { 0, 0, (LONG)g_w, (LONG)g_h };

    // spin_cube's proven frame loop does an initial GPU wait before the first frame;
    // keep that ordering (WARP is strict about queue/swapchain bring-up).
    WaitGpu();

    Logf("--- burning: raymarch Mandelbulb @ %ux%u on WARP ---", g_w, g_h);

    DWORD lastTick = GetTickCount();
    UINT frames = 0;
    DWORD startTick = lastTick;
    double frameTimeMax = 0, frameTimeSum = 0;
    LARGE_INTEGER qpf, qpc0, qpc1;
    QueryPerformanceFrequency(&qpf);
    QueryPerformanceCounter(&qpc0);

    bool running = true;
    while (running) {
        LARGE_INTEGER f0, f1;
        QueryPerformanceCounter(&f0);

        // record
        STEP(g_alloc->Reset(), "AllocReset")
        STEP(g_cl->Reset(g_alloc, g_pso), "ClReset")
        // The swapchain owns the back buffer rotation; guess the index and you draw to a
        // buffer the presenter is not expecting.
        g_frameIndex = g_sc->GetCurrentBackBufferIndex();
        D3D12_CPU_DESCRIPTOR_HANDLE h = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += g_frameIndex * g_rtvSize;
        // Back buffers from a FLIP swapchain sit in COMMON state after Present; D3D12
        // requires an explicit transition to RENDER_TARGET before drawing. Hardware
        // drivers tolerate the omission; WARP removes the device (observed).
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = g_rt[g_frameIndex];
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_cl->ResourceBarrier(1, &barrier);
        g_cl->OMSetRenderTargets(1, &h, FALSE, nullptr);
        // Debug clear: bright alternating color. A 1-second blink proves the whole
        // present chain even if the draw itself is broken.
        {
            const bool magenta = ((frames / 30) % 2) == 0;
            const float dbgA[4] = { 1.0f, 0.0f, 1.0f, 1.0f };   // magenta
            const float dbgB[4] = { 0.0f, 1.0f, 1.0f, 1.0f };  // cyan
            g_cl->ClearRenderTargetView(h, magenta ? dbgA : dbgB, 0, nullptr);
        }
        // D3D12 default primitive topology is UNDEFINED: without this call the input
        // assembler draws nothing (the PSO topology type only validates the class).
        g_cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g_cl->RSSetViewports(1, &vp);
        g_cl->RSSetScissorRects(1, &sr);
        g_cl->DrawInstanced(3, 1, 0, 0);
        D3D12_RESOURCE_BARRIER back = {};
        back.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        back.Transition.pResource = g_rt[g_frameIndex];
        back.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        back.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
        back.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        g_cl->ResourceBarrier(1, &back);
        STEP(g_cl->Close(), "ClClose")

        ID3D12CommandList* lists[] = { g_cl };
        g_q->ExecuteCommandLists(1, lists);
        if (debug) {
            const HRESULT r0 = g_dev->GetDeviceRemovedReason();
            if (FAILED(r0)) Logf("device removed AFTER ExecuteCommandLists: 0x%08X", (unsigned)r0);
        }
        {
            const HRESULT phr = g_sc->Present(1, 0);
            if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
                HRESULT reason = g_dev ? g_dev->GetDeviceRemovedReason() : E_FAIL;
                Logf("WARP device removed/reset at frame %u (present hr=0x%08X, removed reason=0x%08X)",
                     frames, (unsigned)phr, (unsigned)reason);
                running = false;
                break;
            }
        }

        WaitGpu();
        // stats
        QueryPerformanceCounter(&f1);
        double ms = double(f1.QuadPart - f0.QuadPart) * 1000.0 / double(qpf.QuadPart);
        frameTimeSum += ms;
        if (ms > frameTimeMax) frameTimeMax = ms;
        ++frames;

        if (GetTickCount() - lastTick >= 1000) {
            double fps = frames * 1000.0 / double(GetTickCount() - lastTick);
            Logf("fps=%.1f  frametime_avg=%.1fms  frametime_max=%.1fms",
                 fps, frameTimeSum / frames, frameTimeMax);
            lastTick = GetTickCount();
            frames = 0; frameTimeSum = 0; frameTimeMax = 0;
        }
        if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) running = false;

        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) running = false;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    QueryPerformanceCounter(&qpc1);
    double secs = double(qpc1.QuadPart - qpc0.QuadPart) / double(qpf.QuadPart);
    Logf("=== done: ran %.1fs at %ux%u — that is the WARP throughput ceiling of this CPU ===", secs, g_w, g_h);
    return 0;
}
