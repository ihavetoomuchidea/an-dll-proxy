// D3D12 -> D3D11 translation layer: exposes an ID3D12Device interface that is backed
// entirely by an ID3D11Device/ID3D11DeviceContext. Only what FL 11_1 hardware actually
// supports is translated; anything the engine asks for that D3D11 cannot represent
// (SM6/DXIL pipelines, mesh shaders, DXR, enhanced barriers, bindless) is reported as
// unsupported at creation time. The engine is expected to skip those features, because
// the capability query layer (CheckFeatureSupport wrapper) reports zeros for them.
//
// Design:
//   * ID3D12Device-derived wrapper: all resource creation delegates to D3D11
//   * Command lists wrap ID3D11DeviceContext with state caching, so the engine's
//     D3D12-style state model maps onto D3D11's retained-mode context
//   * Root signatures and pipeline states are stored as opaque blobs; when a pipeline
//     needs SM6 compilation the wrapper reports E_INVALIDARG so the engine skips it
#pragma once

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi.h>

// Creates a D3D12-compatible device backed by a D3D11 device at the given feature level.
// Returns E_NOINTERFACE if riid is not a D3D12 device interface this build understands.
HRESULT CreateD3D12On11WrapperDevice(D3D_FEATURE_LEVEL fl, REFIID riid, void** ppDevice);

// D3D11CreateDevice + the wrapper, in one call. Driver type must be HARDWARE or WARP.
HRESULT CreateWrapperDeviceStack(D3D_DRIVER_TYPE driverType, D3D_FEATURE_LEVEL fl,
                                 REFIID riid, void** ppDevice);
