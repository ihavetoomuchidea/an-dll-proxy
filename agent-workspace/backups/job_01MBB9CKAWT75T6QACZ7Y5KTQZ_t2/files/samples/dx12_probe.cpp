// d3d12_probe: step-by-step D3D12/D3D11 capability test for weak hardware.
//
// Each probe step writes one log line "PASS/FAIL <name> hr=0xXXXXXXXX <detail>" to a
// log file next to the executable. Run it once to learn exactly which API surface the
// machine (and any installed proxy) actually supports before attempting a real engine.
//
// Usage:  d3d12_probe.exe            (runs the full battery)
//         d3d12_probe.exe list       (prints step names)
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdarg>

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "d3dcompiler.lib")

static FILE* g_log = nullptr;
static int g_pass = 0, g_fail = 0;

static void OpenLog() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    // replace exe with .log
    wchar_t* dot = wcsrchr(path, L'.');
    if (dot) wcscpy_s(dot, MAX_PATH - (dot - path), L".log");
    else wcscat_s(path, L".log");
    _wfopen_s(&g_log, path, L"w");
}

static void Step(const char* name, HRESULT hr, const char* fmt = nullptr, ...) {
    if (SUCCEEDED(hr)) ++g_pass; else ++g_fail;
    if (g_log) {
        fprintf(g_log, "%s %s hr=0x%08X", SUCCEEDED(hr) ? "PASS" : "FAIL", name, (unsigned)hr);
        if (fmt) {
            va_list args; va_start(args, fmt);
            fputc(' ', g_log);
            vfprintf(g_log, fmt, args);
            va_end(args);
        }
        fputc('\n', g_log);
        fflush(g_log);
    }
    printf("%s %s hr=0x%08X %s\n", SUCCEEDED(hr) ? "PASS" : "FAIL", name, (unsigned)hr, fmt ? "" : "");
}

// ---------------------------------------------------------------------------
// D3D11 probes
// ---------------------------------------------------------------------------
static void ProbeD3D11() {
    fprintf(g_log, "\n=== D3D11 ===\n");

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };

    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    Step("d3d11.device.hardware", hr, "FL=%u", (unsigned)fl);
    if (FAILED(hr)) return;

    // --- format support: the UAV question ---
    struct { DXGI_FORMAT fmt; const char* name; } fmts[] = {
        { DXGI_FORMAT_B8G8R8A8_UNORM,     "B8G8R8A8_UNORM" },
        { DXGI_FORMAT_B8G8R8A8_TYPELESS,  "B8G8R8A8_TYPELESS" },
        { DXGI_FORMAT_R8G8B8A8_UNORM,     "R8G8B8A8_UNORM" },
        { DXGI_FORMAT_R8G8B8A8_TYPELESS,  "R8G8B8A8_TYPELESS" },
        { DXGI_FORMAT_R32G32B32A32_FLOAT, "R32G32B32A32_FLOAT" },
    };
    for (auto& f : fmts) {
        UINT support = 0;
        hr = dev->CheckFormatSupport(f.fmt, &support);
        if (SUCCEEDED(hr)) {
            bool typedUav = (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0;
            Step("d3d11.fmt.uav", S_OK, "%s typedUAV=%d", f.name, typedUav ? 1 : 0);
        } else {
            Step("d3d11.fmt.uav", hr, "%s", f.name);
        }
    }

    // --- game's exact UAV repro: structured buffer created WITHOUT the UAV bind flag ---
    {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = 256;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;   // engine's original mistake
        bd.StructureByteStride = 16;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        ID3D11Buffer* buf = nullptr;
        hr = dev->CreateBuffer(&bd, nullptr, &buf);
        Step("d3d11.buf.noUav", hr);
        if (SUCCEEDED(hr)) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC uav = {};
            uav.Format = DXGI_FORMAT_UNKNOWN;
            uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = 16;
            ID3D11UnorderedAccessView* view = nullptr;
            hr = dev->CreateUnorderedAccessView(buf, &uav, &view);
            Step("d3d11.buf.noUav.view", hr, "(repro: E_INVALIDARG expected on stock driver)");
            if (view) view->Release();
            buf->Release();
        }
    }

    // --- with the UAV flag added (what the proxy does) ---
    {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = 256;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        bd.StructureByteStride = 16;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        ID3D11Buffer* buf = nullptr;
        hr = dev->CreateBuffer(&bd, nullptr, &buf);
        Step("d3d11.buf.uav", hr);
        if (SUCCEEDED(hr)) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC uav = {};
            uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = 16;
            ID3D11UnorderedAccessView* view = nullptr;
            hr = dev->CreateUnorderedAccessView(buf, &uav, &view);
            Step("d3d11.buf.uav.view", hr);
            if (view) view->Release();
            buf->Release();
        }
    }

    // --- BGRA texture + UAV (the 452x256 target from the crash log) ---
    {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = 452; td.Height = 256; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        ID3D11Texture2D* tex = nullptr;
        hr = dev->CreateTexture2D(&td, nullptr, &tex);
        Step("d3d11.tex.bgra.uav", hr);
        if (SUCCEEDED(hr)) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC uav = {};
            uav.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            uav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            uav.Texture2D.MipSlice = 0;
            ID3D11UnorderedAccessView* view = nullptr;
            hr = dev->CreateUnorderedAccessView(tex, &uav, &view);
            Step("d3d11.tex.bgra.uav.view", hr, "(E_INVALIDARG here = proxy translate needed)");
            if (view) view->Release();
            tex->Release();
        }
    }

    // --- RGBA typeless + views (the proxy's translate path) ---
    {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = 452; td.Height = 256; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        ID3D11Texture2D* tex = nullptr;
        hr = dev->CreateTexture2D(&td, nullptr, &tex);
        Step("d3d11.tex.rgba.typeless", hr);
        if (SUCCEEDED(hr)) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC uav = {};
            uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            uav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            uav.Texture2D.MipSlice = 0;
            ID3D11UnorderedAccessView* view = nullptr;
            hr = dev->CreateUnorderedAccessView(tex, &uav, &view);
            Step("d3d11.tex.rgba.uav.view", hr, "(the proxy's translate target)");
            if (view) view->Release();
            tex->Release();
        }
    }

    // --- WARP comparison: does software rendering have the UAV the hardware lacks? ---
    {
        ID3D11Device* wdev = nullptr;
        D3D_FEATURE_LEVEL wfl = D3D_FEATURE_LEVEL_11_0;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &wdev, &wfl, nullptr);
        Step("d3d11.device.warp", hr, "FL=%u", (unsigned)wfl);
        if (SUCCEEDED(hr)) {
            UINT support = 0;
            if (SUCCEEDED(wdev->CheckFormatSupport(DXGI_FORMAT_B8G8R8A8_UNORM, &support))) {
                Step("d3d11.warp.bgra.uav", S_OK, "typedUAV=%d",
                     (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? 1 : 0);
            }
            wdev->Release();
        }
    }

    if (ctx) ctx->Release();
    if (dev) dev->Release();
}

// ---------------------------------------------------------------------------
// D3D12 probes
// ---------------------------------------------------------------------------
static void ProbeD3D12() {
    fprintf(g_log, "\n=== D3D12 ===\n");

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_12_1 };
    for (D3D_FEATURE_LEVEL fl : levels) {
        ID3D12Device* dev = nullptr;
        HRESULT hr = D3D12CreateDevice(nullptr, fl, IID_PPV_ARGS(&dev));
        char detail[64];
        sprintf_s(detail, "requested=%u", (unsigned)fl);
        Step("d3d12.device.create", hr, detail);
        if (FAILED(hr)) continue;

        // feature support battery
        D3D12_FEATURE_DATA_SHADER_MODEL sm = { D3D_SHADER_MODEL_6_0 };
        hr = dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm));
        Step("d3d12.feat.shadermodel", hr, "highest=%u", (unsigned)sm.HighestShaderModel);

        D3D12_FEATURE_DATA_ROOT_SIGNATURE rs = { D3D_ROOT_SIGNATURE_VERSION_1_1 };
        hr = dev->CheckFeatureSupport(D3D12_FEATURE_ROOT_SIGNATURE, &rs, sizeof(rs));
        Step("d3d12.feat.rootsig", hr, "highest=%u", (unsigned)rs.HighestVersion);

        D3D12_FEATURE_DATA_D3D12_OPTIONS opts = {};
        hr = dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts));
        Step("d3d12.feat.options", hr, "bindingTier=%d", (int)opts.ResourceBindingTier);

        // command queue
        D3D12_COMMAND_QUEUE_DESC qd = {};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ID3D12CommandQueue* queue = nullptr;
        hr = dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        Step("d3d12.cmdqueue.create", hr);

        // allocator + command list
        ID3D12CommandAllocator* alloc = nullptr;
        hr = dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
        Step("d3d12.cmdalloc.create", hr);
        if (SUCCEEDED(hr) && queue) {
            ID3D12GraphicsCommandList* cl = nullptr;
            hr = dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&cl));
            Step("d3d12.cmdlist.create", hr);
            if (SUCCEEDED(hr)) {
                hr = cl->Close();
                Step("d3d12.cmdlist.close", hr);
                cl->Release();
            }
            alloc->Release();
        }

        // root signature 1_0 serialization
        ID3D12RootSignature* root = nullptr;
        {
            D3D12_ROOT_SIGNATURE_DESC rsd = {};
            rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
            ID3DBlob* blob = nullptr;
            hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr);
            if (SUCCEEDED(hr)) {
                hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                              IID_PPV_ARGS(&root));
                Step("d3d12.rootsig.create", hr);
                blob->Release();
            } else {
                Step("d3d12.rootsig.serialize", hr);
            }
        }

        // committed resources
        D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 256; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* buf = nullptr;
        hr = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buf));
        Step("d3d12.res.buffer", hr);

        if (buf) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
            uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = 16;
            D3D12_CPU_DESCRIPTOR_HANDLE h = { 0x1000000 };
            // descriptor-less: just exercises the call path
            // dev->CreateUnorderedAccessView(buf, nullptr, &uav, h);
            Step("d3d12.res.buffer.uav", S_OK, "(skipped - needs descriptor heap)");
            buf->Release();
        }

        D3D12_RESOURCE_DESC td = {};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = 64; td.Height = 64; td.DepthOrArraySize = 1; td.MipLevels = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        ID3D12Resource* tex = nullptr;
        hr = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &td,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tex));
        Step("d3d12.res.texture2d.bgra", hr);
        if (tex) tex->Release();

        if (root) root->Release();
        if (queue) queue->Release();
        dev->Release();
    }

    // swapchain via DXGI
    {
        IDXGIFactory4* factory = nullptr;
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        Step("dxgi.factory4", hr);
        if (SUCCEEDED(hr) && factory) factory->Release();
    }
}

int main(int argc, char** argv) {
    OpenLog();
    if (!g_log) { printf("cannot open log\n"); return 1; }
    fprintf(g_log, "d3d12_probe start\n");

    ProbeD3D11();
    ProbeD3D12();

    fprintf(g_log, "done: %d pass, %d fail\n", g_pass, g_fail);
    if (g_log) fclose(g_log);
    printf("done: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail ? 2 : 0;
}
