// Minimal D3D12 spinning cube sample (x64).
// Build as a Windows app. Place d3d12.dll proxy next to the exe to test it.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <stdexcept>
#include <string>
#include <cstdio>
#include <cstdarg>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
using namespace DirectX;

static const UINT kFrameCount = 2;
static const UINT kWidth = 800;
static const UINT kHeight = 600;

struct Vertex { XMFLOAT3 pos; XMFLOAT4 color; };

static FILE* g_logFile = nullptr;

static void LogInit() {
    if (g_logFile) return;
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    for (DWORD i = n; i > 0; --i) {
        if (path[i - 1] == L'\\' || path[i - 1] == L'/') { path[i] = L'\0'; break; }
    }
    wchar_t logPath[MAX_PATH] = {};
    wcsncat_s(logPath, path, _TRUNCATE);
    wcsncat_s(logPath, L"d3d12_spin_cube.log", _TRUNCATE);
    _wfopen_s(&g_logFile, logPath, L"w");
}

static void Logf(const char* fmt, ...) {
    if (!g_logFile) return;
    SYSTEMTIME st{}; GetLocalTime(&st);
    fprintf(g_logFile, "[%02u:%02u:%02u.%03u] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap; va_start(ap, fmt); vfprintf(g_logFile, fmt, ap); va_end(ap);
    fprintf(g_logFile, "\n");
    fflush(g_logFile);
}

static void LogClose() {
    if (g_logFile) { fclose(g_logFile); g_logFile = nullptr; }
}

static inline void ThrowIfFailed(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char buf[256];
        sprintf_s(buf, "%s failed: 0x%08X", what, (unsigned)hr);
        Logf("ERROR: %s", buf);
        MessageBoxA(nullptr, buf, "D3D12 Spin Cube", MB_ICONERROR | MB_OK);
        throw std::runtime_error(buf);
    }
    Logf("OK: %s", what);
}

static void WaitForGpu(ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64& fenceValue, HANDLE fenceEvent) {
    const UINT64 v = fenceValue;
    ThrowIfFailed(queue->Signal(fence, v), "Signal");
    fenceValue++;
    if (fence->GetCompletedValue() < v) {
        ThrowIfFailed(fence->SetEventOnCompletion(v, fenceEvent), "SetEventOnCompletion");
        WaitForSingleObject(fenceEvent, INFINITE);
    }
}

static ComPtr<ID3DBlob> CompileShader(const char* src, const char* entry, const char* target) {
    ComPtr<ID3DBlob> blob, err;
    HRESULT hr = D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, entry, target,
        D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &err);
    if (FAILED(hr)) {
        if (err) MessageBoxA(nullptr, (const char*)err->GetBufferPointer(), "Shader compile error", MB_ICONERROR | MB_OK);
        ThrowIfFailed(hr, "D3DCompile");
    }
    return blob;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        break;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

static HWND CreateAppWindow(HINSTANCE hInst, int nCmdShow) {
    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = "D3D12SpinCube";
    RegisterClassExA(&wc);

    RECT rc = { 0, 0, (LONG)kWidth, (LONG)kHeight };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowA(wc.lpszClassName, "D3D12 Spinning Cube (FL11_1 test)",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, hInst, nullptr);
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);
    return hwnd;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    LogInit();
    Logf("=== d3d12_spin_cube start ===");
    try {
        // Log which d3d12 DLL is actually loaded (should be proxy when placed next to exe)
        HMODULE hD3D12 = GetModuleHandleW(L"d3d12.dll");
        if (hD3D12) {
            wchar_t modPath[MAX_PATH] = {};
            GetModuleFileNameW(hD3D12, modPath, MAX_PATH);
            Logf("d3d12.dll module: %ls", modPath);
        } else {
            Logf("d3d12.dll not loaded yet (will load on first call)");
        }
        HMODULE hCore = GetModuleHandleW(L"D3D12Core.dll");
        if (hCore) {
            wchar_t modPath[MAX_PATH] = {};
            GetModuleFileNameW(hCore, modPath, MAX_PATH);
            Logf("D3D12Core.dll module: %ls", modPath);
        }

        HWND hwnd = CreateAppWindow(hInst, nCmdShow);
        Logf("HWND created: %p", (void*)hwnd);

        UINT dxgiFactoryFlags = 0;
#if defined(_DEBUG)
        {
            ComPtr<ID3D12Debug> debug;
            if (SUCCEEDED(D3D12GetDebugInterface(__uuidof(ID3D12Debug), (void**)debug.GetAddressOf()))) {
                debug->EnableDebugLayer();
                dxgiFactoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
            }
        }
#endif
        ComPtr<IDXGIFactory4> factory;
        ThrowIfFailed(CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");

        // Pick hardware adapter
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 desc;
            adapter->GetDesc1(&desc);
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, _uuidof(ID3D12Device), nullptr))) {
                break;
            }
            adapter.Reset();
        }

        ComPtr<ID3D12Device> device;
        {
            HRESULT hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
            if (FAILED(hr)) {
                Logf("D3D12CreateDevice(11_0) failed: 0x%08X, trying WARP...", (unsigned)hr);
                ComPtr<IDXGIAdapter> warp;
                ThrowIfFailed(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "EnumWarpAdapter");
                ThrowIfFailed(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice (WARP)");
            } else {
                Logf("OK: D3D12CreateDevice(11_0)");
            }
        }

        // Log/query a few features (this exercises CheckFeatureSupport, which the proxy hooks)
        {
            D3D12_FEATURE_DATA_FEATURE_LEVELS levels = {};
            D3D_FEATURE_LEVEL requested[] = { D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
            levels.NumFeatureLevels = _countof(requested);
            levels.pFeatureLevelsRequested = requested;
            HRESULT hr = device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &levels, sizeof(levels));
            Logf("CheckFeatureSupport(FEATURE_LEVELS) hr=0x%08X Max=0x%x", (unsigned)hr, (unsigned)levels.MaxSupportedFeatureLevel);
            D3D12_FEATURE_DATA_SHADER_MODEL sm = { D3D_SHADER_MODEL_6_6 };
            hr = device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm));
            Logf("CheckFeatureSupport(SHADER_MODEL) hr=0x%08X Highest=0x%x", (unsigned)hr, (unsigned)sm.HighestShaderModel);
            D3D12_FEATURE_DATA_D3D12_OPTIONS opts = {};
            hr = device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts));
            Logf("CheckFeatureSupport(OPTIONS) hr=0x%08X ResourceBindingTier=%d ResourceHeapTier=%d", (unsigned)hr, (int)opts.ResourceBindingTier, (int)opts.ResourceHeapTier);
        }

        // Command queue
        D3D12_COMMAND_QUEUE_DESC qdesc = {};
        qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ComPtr<ID3D12CommandQueue> queue;
        ThrowIfFailed(device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");

        // Swap chain
        DXGI_SWAP_CHAIN_DESC1 scDesc = {};
        scDesc.BufferCount = kFrameCount;
        scDesc.Width = kWidth;
        scDesc.Height = kHeight;
        scDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scDesc.SampleDesc.Count = 1;

        ComPtr<IDXGISwapChain1> swapChain1;
        ThrowIfFailed(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &scDesc, nullptr, nullptr, &swapChain1), "CreateSwapChainForHwnd");
        ThrowIfFailed(factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");
        ComPtr<IDXGISwapChain3> swapChain;
        ThrowIfFailed(swapChain1.As(&swapChain), "SwapChain As");

        UINT frameIndex = swapChain->GetCurrentBackBufferIndex();

        // RTV heap
        D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc = {};
        rtvHeapDesc.NumDescriptors = kFrameCount;
        rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        ComPtr<ID3D12DescriptorHeap> rtvHeap;
        ThrowIfFailed(device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&rtvHeap)), "CreateDescriptorHeap RTV");
        UINT rtvStride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

        ComPtr<ID3D12Resource> renderTargets[kFrameCount];
        for (UINT i = 0; i < kFrameCount; ++i) {
            ThrowIfFailed(swapChain->GetBuffer(i, IID_PPV_ARGS(&renderTargets[i])), "GetBuffer");
            D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
            rtv.ptr += (SIZE_T)i * rtvStride;
            device->CreateRenderTargetView(renderTargets[i].Get(), nullptr, rtv);
        }

        ComPtr<ID3D12CommandAllocator> allocator;
        ThrowIfFailed(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "CreateCommandAllocator");

        // Root signature with one CBV
        D3D12_ROOT_PARAMETER param = {};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        param.Descriptor.ShaderRegister = 0;
        param.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.NumParameters = 1;
        rsDesc.pParameters = &param;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> rsBlob, rsErr;
        ThrowIfFailed(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &rsErr), "SerializeRootSignature");
        ComPtr<ID3D12RootSignature> rootSig;
        ThrowIfFailed(device->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig)), "CreateRootSignature");

        // Shaders
        const char* hlsl = R"HLSL(
cbuffer CB : register(b0) { float4x4 mvp; };
struct VSIn { float3 pos : POSITION; float4 col : COLOR; };
struct PSIn { float4 pos : SV_POSITION; float4 col : COLOR; };
PSIn VSMain(VSIn i) { PSIn o; o.pos = mul(float4(i.pos,1), mvp); o.col = i.col; return o; }
float4 PSMain(PSIn i) : SV_TARGET { return i.col; }
)HLSL";
        ComPtr<ID3DBlob> vs = CompileShader(hlsl, "VSMain", "vs_5_0");
        ComPtr<ID3DBlob> ps = CompileShader(hlsl, "PSMain", "ps_5_0");

        D3D12_INPUT_ELEMENT_DESC input[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
        psoDesc.pRootSignature = rootSig.Get();
        psoDesc.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
        psoDesc.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
        psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        psoDesc.SampleMask = UINT_MAX;
        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
        psoDesc.RasterizerState.FrontCounterClockwise = FALSE;
        psoDesc.RasterizerState.DepthClipEnable = TRUE;
        psoDesc.InputLayout = { input, _countof(input) };
        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        psoDesc.NumRenderTargets = 1;
        psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        psoDesc.SampleDesc.Count = 1;
        ComPtr<ID3D12PipelineState> pso;
        ThrowIfFailed(device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&pso)), "CreateGraphicsPipelineState");

        ComPtr<ID3D12GraphicsCommandList> cmdList;
        ThrowIfFailed(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pso.Get(), IID_PPV_ARGS(&cmdList)), "CreateCommandList");
        ThrowIfFailed(cmdList->Close(), "Close cmdList");

        // Cube vertices (36 verts, pos+color)
        Vertex cubeVerts[] = {
            // Front (+Z) red
            {{-1,-1, 1},{1,0,0,1}}, {{-1, 1, 1},{1,0,0,1}}, {{ 1, 1, 1},{1,0,0,1}},
            {{-1,-1, 1},{1,0,0,1}}, {{ 1, 1, 1},{1,0,0,1}}, {{ 1,-1, 1},{1,0,0,1}},
            // Back (-Z) green
            {{ 1,-1,-1},{0,1,0,1}}, {{ 1, 1,-1},{0,1,0,1}}, {{-1, 1,-1},{0,1,0,1}},
            {{ 1,-1,-1},{0,1,0,1}}, {{-1, 1,-1},{0,1,0,1}}, {{-1,-1,-1},{0,1,0,1}},
            // Left (-X) blue
            {{-1,-1,-1},{0,0,1,1}}, {{-1, 1,-1},{0,0,1,1}}, {{-1, 1, 1},{0,0,1,1}},
            {{-1,-1,-1},{0,0,1,1}}, {{-1, 1, 1},{0,0,1,1}}, {{-1,-1, 1},{0,0,1,1}},
            // Right (+X) yellow
            {{ 1,-1, 1},{1,1,0,1}}, {{ 1, 1, 1},{1,1,0,1}}, {{ 1, 1,-1},{1,1,0,1}},
            {{ 1,-1, 1},{1,1,0,1}}, {{ 1, 1,-1},{1,1,0,1}}, {{ 1,-1,-1},{1,1,0,1}},
            // Top (+Y) cyan
            {{-1, 1, 1},{0,1,1,1}}, {{-1, 1,-1},{0,1,1,1}}, {{ 1, 1,-1},{0,1,1,1}},
            {{-1, 1, 1},{0,1,1,1}}, {{ 1, 1,-1},{0,1,1,1}}, {{ 1, 1, 1},{0,1,1,1}},
            // Bottom (-Y) magenta
            {{-1,-1,-1},{1,0,1,1}}, {{-1,-1, 1},{1,0,1,1}}, {{ 1,-1, 1},{1,0,1,1}},
            {{-1,-1,-1},{1,0,1,1}}, {{ 1,-1, 1},{1,0,1,1}}, {{ 1,-1,-1},{1,0,1,1}},
        };
        const UINT vbSize = sizeof(cubeVerts);

        D3D12_HEAP_PROPERTIES uploadHeap = {};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC bufDesc = {};
        bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufDesc.Width = vbSize;
        bufDesc.Height = 1;
        bufDesc.DepthOrArraySize = 1;
        bufDesc.MipLevels = 1;
        bufDesc.SampleDesc.Count = 1;
        bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        ComPtr<ID3D12Resource> vertexBuffer;
        ThrowIfFailed(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&vertexBuffer)), "CreateCommittedResource VB");
        void* mapped = nullptr;
        D3D12_RANGE readRange = { 0, 0 };
        ThrowIfFailed(vertexBuffer->Map(0, &readRange, &mapped), "Map VB");
        memcpy(mapped, cubeVerts, vbSize);
        vertexBuffer->Unmap(0, nullptr);

        D3D12_VERTEX_BUFFER_VIEW vbView = {};
        vbView.BufferLocation = vertexBuffer->GetGPUVirtualAddress();
        vbView.StrideInBytes = sizeof(Vertex);
        vbView.SizeInBytes = vbSize;

        // Constant buffer (256-byte aligned)
        const UINT cbSize = (sizeof(XMFLOAT4X4) + 255) & ~255u;
        D3D12_RESOURCE_DESC cbDesc = bufDesc;
        cbDesc.Width = cbSize;
        ComPtr<ID3D12Resource> constantBuffer;
        ThrowIfFailed(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &cbDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&constantBuffer)), "CreateCommittedResource CB");
        UINT8* cbMapped = nullptr;
        ThrowIfFailed(constantBuffer->Map(0, &readRange, reinterpret_cast<void**>(&cbMapped)), "Map CB");

        // Sync objects
        ComPtr<ID3D12Fence> fence;
        ThrowIfFailed(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
        UINT64 fenceValue = 1;
        HANDLE fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);

        // Main loop
        MSG msg = {};
        float angle = 0.0f;
        while (msg.message != WM_QUIT) {
            if (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
                continue;
            }

            // Update
            angle += 0.01f;
            XMMATRIX world = XMMatrixRotationY(angle) * XMMatrixRotationX(angle * 0.7f);
            XMVECTOR eye = XMVectorSet(0.0f, 1.5f, -4.0f, 0.0f);
            XMVECTOR at = XMVectorSet(0.0f, 0.0f, 0.0f, 0.0f);
            XMVECTOR up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
            XMMATRIX view = XMMatrixLookAtLH(eye, at, up);
            XMMATRIX proj = XMMatrixPerspectiveFovLH(XM_PIDIV4, (float)kWidth / (float)kHeight, 0.1f, 100.0f);
            XMMATRIX mvp = XMMatrixTranspose(world * view * proj); // HLSL default column-major in mul; transpose for row-major storage
            XMFLOAT4X4 mvpF;
            XMStoreFloat4x4(&mvpF, mvp);
            memcpy(cbMapped, &mvpF, sizeof(mvpF));

            // Render
            ThrowIfFailed(allocator->Reset(), "Allocator Reset");
            ThrowIfFailed(cmdList->Reset(allocator.Get(), pso.Get()), "CmdList Reset");

            D3D12_RESOURCE_BARRIER barrier = {};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = renderTargets[frameIndex].Get();
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            cmdList->ResourceBarrier(1, &barrier);

            D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
            rtv.ptr += (SIZE_T)frameIndex * rtvStride;
            const float clearColor[] = { 0.05f, 0.05f, 0.1f, 1.0f };
            cmdList->ClearRenderTargetView(rtv, clearColor, 0, nullptr);

            cmdList->SetGraphicsRootSignature(rootSig.Get());
            cmdList->SetGraphicsRootConstantBufferView(0, constantBuffer->GetGPUVirtualAddress());
            D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)kWidth, (float)kHeight, 0.0f, 1.0f };
            D3D12_RECT sc = { 0, 0, (LONG)kWidth, (LONG)kHeight };
            cmdList->RSSetViewports(1, &vp);
            cmdList->RSSetScissorRects(1, &sc);
            cmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmdList->IASetVertexBuffers(0, 1, &vbView);
            cmdList->DrawInstanced(36, 1, 0, 0);

            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            cmdList->ResourceBarrier(1, &barrier);

            ThrowIfFailed(cmdList->Close(), "CmdList Close");
            ID3D12CommandList* lists[] = { cmdList.Get() };
            queue->ExecuteCommandLists(1, lists);

            ThrowIfFailed(swapChain->Present(1, 0), "Present");

            WaitForGpu(queue.Get(), fence.Get(), fenceValue, fenceEvent);
            frameIndex = swapChain->GetCurrentBackBufferIndex();
        }

        WaitForGpu(queue.Get(), fence.Get(), fenceValue, fenceEvent);
        CloseHandle(fenceEvent);
        Logf("=== clean exit ===");
        LogClose();
        return 0;
    } catch (const std::exception& e) {
        Logf("EXCEPTION: %s", e.what());
        LogClose();
        return 1;
    } catch (...) {
        Logf("EXCEPTION: unknown");
        LogClose();
        return 1;
    }
}








