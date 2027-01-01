#pragma once
#include <windows.h>
#include <d3d11.h>

// Installs the per-process device vtable interception on the first ID3D11Device
// created through the proxy. Later devices reuse the same replacement vtable.
//
// What gets intercepted:
//   ID3D11Device::CreateBuffer              - may add D3D11_BIND_UNORDERED_ACCESS before
//                                             creation (impossible to add afterwards),
//                                             may repair missing raw-view stride.
//   ID3D11Device::CreateTexture1D/2D/3D     - may add D3D11_BIND_UNORDERED_ACCESS when the
//                                             format genuinely supports typed UAVs.
//   ID3D11Device::CreateUnorderedAccessView - full diagnosis on failure: view desc,
//                                             resource desc, format support.
//   ID3D11Device::CheckFeatureSupport       - logging only (never lies about capabilities).
void InstallD3D11DeviceHook(ID3D11Device* device);

// Diagnostics helpers usable from the device-creation wrapper.
const char* D3D11FeatureName(D3D11_FEATURE f);
const char* DriverTypeName(D3D11_DRIVER_TYPE t);
const char* FLNameD3D11(D3D_FEATURE_LEVEL fl);
void LogD3D11CreateArgs(
    IDXGIAdapter* adapter,
    D3D11_DRIVER_TYPE driverType,
    UINT flags,
    const D3D_FEATURE_LEVEL* levels,
    UINT levelCount);
