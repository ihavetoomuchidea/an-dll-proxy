// dx11_sampler: visual D3D11 test that renders a spinning cube AND exercises the exact
// API surface the engine dies on (BGRA typed UAV). Place dxvk's d3d11.dll + dxgi.dll next
// to the exe: if the cube renders, D3D11-on-Vulkan works on this machine.
//
// The window title reports the real d3d11 module path, so you can see whether the proxy
// (DXVK) is actually loaded or Windows fell back to the system driver.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdio>
#include <stdexcept>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
using namespace DirectX;

static FILE* g_log = nullptr;
static int g_pass = 0, g_fail = 0;

static void Step(HRESULT hr, const char* name) {
    SUCCEEDED(hr) ? ++g_pass : ++g_fail;
    if (g_log) {
        fprintf(g_log, "%s %-36s hr=0x%08X\n", SUCCEEDED(hr) ? "PASS" : "FAIL", name, (unsigned)hr);
        fflush(g_log);
    }
}

struct Vertex { XMFLOAT3 pos; XMFLOAT4 color; };

// ---------------------------------------------------------------------------
static const char* kVS = R"(
struct VIn { float4 pos : POSITION; float4 col : COLOR; };
struct VOut { float4 pos : SV_POSITION; float4 col : COLOR; };
cbuffer Cb : register(b0) { float4x4 world; float4x4 view; float4x4 proj; };
VOut main(VIn i) {
    VOut o;
    o.pos = mul(i.pos, world);
    o.pos = mul(o.pos, view);
    o.pos = mul(o.pos, proj);
    o.col = i.col;
    return o;
}
)";
static const char* kPS = R"(
struct VOut { float4 pos : SV_POSITION; float4 col : COLOR; };
float4 main(VOut i) : SV_Target { return i.col; }
)";
// The engine's exact failing operation: typed UAV write on a BGRA texture.
static const char* kCS = R"(
RWTexture2D<float4> g_tex : register(u0);
[numthreads(8,8,1)]
void main(uint3 tid : SV_DispatchThreadID) {
    uint w, h; g_tex.GetDimensions(w, h);
    if (tid.x < w && tid.y < h) g_tex[tid.xy] = float4(1.0, 0.5, 0.0, 1.0);
}
)";

// ---------------------------------------------------------------------------
static ComPtr<ID3D11Device> g_dev;
static ComPtr<ID3D11DeviceContext> g_ctx;
static ComPtr<IDXGISwapChain> g_sc;
static ComPtr<ID3D11RenderTargetView> g_rtv;
static ComPtr<ID3D11Texture2D> g_uavTex;
static ComPtr<ID3D11UnorderedAccessView> g_uav;
static ComPtr<ID3D11ComputeShader> g_cs;
static ComPtr<ID3D11Buffer> g_vb, g_ib, g_cb;
static ComPtr<ID3D11VertexShader> g_vs;
static ComPtr<ID3D11PixelShader> g_ps;
static ComPtr<ID3D11InputLayout> g_layout;

static void CreateGraphics(UINT w, UINT h, HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferDesc.Width = w; sd.BufferDesc.Height = h;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.BufferDesc.RefreshRate = { 60, 1 };
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.OutputWindow = hwnd;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    Step(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
        &sd, &g_sc, &g_dev, &fl, &g_ctx), "D3D11CreateDeviceAndSwapChain");

    if (!g_sc) return;
    ComPtr<ID3D11Texture2D> back;
    Step(g_sc->GetBuffer(0, IID_PPV_ARGS(&back)), "GetBuffer");
    if (back) Step(g_dev->CreateRenderTargetView(back.Get(), nullptr, &g_rtv), "CreateRTV(back)");

    // cube geometry
    const Vertex verts[] = {
        { {-1,-1,-1}, {1,0,0,1} }, { { 1,-1,-1}, {0,1,0,1} },
        { { 1, 1,-1}, {0,0,1,1} }, { {-1, 1,-1}, {1,1,0,1} },
        { {-1,-1, 1}, {1,0,1,1} }, { { 1,-1, 1}, {0,1,1,1} },
        { { 1, 1, 1}, {1,1,1,1} }, { {-1, 1, 1}, {0.5,0.2,0.8,1} },
    };
    const WORD idx[] = {
        0,1,2, 0,2,3,  4,5,6, 4,6,7,  0,4,5, 0,5,1,
        2,6,7, 2,7,3,  0,7,4, 0,4,3,  1,5,6, 1,6,2,
    };
    D3D11_BUFFER_DESC bd = {};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.ByteWidth = sizeof(verts);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA ini = { verts, 0, 0 };
    Step(g_dev->CreateBuffer(&bd, &ini, &g_vb), "CreateBuffer(VB)");
    bd.ByteWidth = sizeof(idx);
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    ini = { idx, 0, 0 };
    Step(g_dev->CreateBuffer(&bd, &ini, &g_ib), "CreateBuffer(IB)");
    bd.ByteWidth = 64;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    Step(g_dev->CreateBuffer(&bd, nullptr, &g_cb), "CreateBuffer(CB)");

    // shaders + layout
    ComPtr<ID3DBlob> vsb, psb, err;
    if (SUCCEEDED(D3DCompile(kVS, strlen(kVS), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsb, &err))) {
        Step(g_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_vs), "CreateVS");
        const D3D11_INPUT_ELEMENT_DESC ied[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        Step(g_dev->CreateInputLayout(ied, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g_layout), "CreateInputLayout");
    } else {
        Step(E_FAIL, "CompileVS");
    }
    if (SUCCEEDED(D3DCompile(kPS, strlen(kPS), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &psb, &err))) {
        Step(g_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_ps), "CreatePS");
    } else {
        Step(E_FAIL, "CompilePS");
    }

    // === the engine's exact failing test: BGRA texture + typed UAV ===
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    Step(g_dev->CreateTexture2D(&td, nullptr, &g_uavTex), "CreateTexture(BGRA+UAV bind)");

    D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
    uavd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    uavd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    uavd.Texture2D.MipSlice = 0;
    Step(g_dev->CreateUnorderedAccessView(g_uavTex.Get(), &uavd, &g_uav), "CreateUAV(BGRA typed)");

    ComPtr<ID3DBlob> csb;
    if (SUCCEEDED(D3DCompile(kCS, strlen(kCS), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &csb, &err))) {
        Step(g_dev->CreateComputeShader(csb->GetBufferPointer(), csb->GetBufferSize(), nullptr, &g_cs), "CreateCS");
    } else {
        Step(E_FAIL, "CompileCS");
    }
}

static void DrawFrame(float t) {
    if (!g_ctx || !g_sc || !g_rtv) return;

    const float bg[4] = { 0.05f, 0.06f, 0.1f, 1.0f };
    g_ctx->ClearRenderTargetView(g_rtv.Get(), bg);

    // matrix stack
    XMMATRIX world = XMMatrixRotationY(t) * XMMatrixRotationX(t * 0.7f);
    XMMATRIX view  = XMMatrixTranslation(0, 0, 5.0f);
    XMMATRIX proj  = XMMatrixPerspectiveFovLH(XM_PIDIV4, 4.0f / 3.0f, 0.1f, 100.0f);
    XMMATRIX wvp[3] = { world, view, proj };
    g_ctx->UpdateSubresource(g_cb.Get(), 0, nullptr, wvp, 0, 0);

    const UINT stride = sizeof(Vertex), offset = 0;
    g_ctx->IASetVertexBuffers(0, 1, g_vb.GetAddressOf(), &stride, &offset);
    g_ctx->IASetIndexBuffer(g_ib.Get(), DXGI_FORMAT_R16_UINT, 0);
    g_ctx->IASetInputLayout(g_layout.Get());
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(g_vs.Get(), nullptr, 0);
    g_ctx->PSSetShader(g_ps.Get(), nullptr, 0);
    g_ctx->VSSetConstantBuffers(0, 1, g_cb.GetAddressOf());
    g_ctx->OMSetRenderTargets(1, g_rtv.GetAddressOf(), nullptr);

    // the engine's failing dispatch: BGRA typed UAV write
    if (g_cs && g_uav) {
        g_ctx->CSSetShader(g_cs.Get(), nullptr, 0);
        g_ctx->CSSetUnorderedAccessViews(0, 1, g_uav.GetAddressOf(), nullptr);
        g_ctx->Dispatch(8, 8, 1);
        ID3D11UnorderedAccessView* nullUav = nullptr;
        g_ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
        g_ctx->CSSetShader(nullptr, nullptr, 0);
    }

    g_ctx->DrawIndexed(36, 0, 0);
    g_sc->Present(1, 0);
}

// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    // log next to the exe
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    wchar_t* dot = wcsrchr(exePath, L'.');
    if (dot) wcscpy_s(dot, MAX_PATH - (dot - exePath), L".log");
    else wcscat_s(exePath, L".log");
    _wfopen_s(&g_log, exePath, L"w");

    // report the real d3d11 module in the window title (proxy vs system)
    HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
    wchar_t d3d11Path[MAX_PATH] = L"?";
    if (d3d11) GetModuleFileNameW(d3d11, d3d11Path, MAX_PATH);
    wchar_t title[512];
    swprintf_s(title, L"dx11_sampler (d3d11: %s)", wcsrchr(d3d11Path, L'\\') ? wcsrchr(d3d11Path, L'\\') + 1 : d3d11Path);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = hInst;
    wc.lpszClassName = L"dx11_sampler_class";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT, 800, 600,
                                nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 1;

    CreateGraphics(800, 600, hwnd);

    MSG msg = {};
    DWORD start = GetTickCount();
    while (true) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) break;
        DrawFrame((GetTickCount() - start) / 1000.0f);
        Sleep(1);
    }
done:
    if (g_log) {
        fprintf(g_log, "done: %d pass, %d fail\n", g_pass, g_fail);
        fclose(g_log);
    }
    return 0;
}
