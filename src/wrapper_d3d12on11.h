// Public surface of the D3D12 -> D3D11 translation wrapper.
#pragma once

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi.h>

// Creates a full D3D12-compatible device stack backed by a D3D11 device (hardware or
// WARP) at the given feature level. Only FL 11_1 and below are delivered; anything the
// engine asks for beyond that reports unsupported so it can be skipped.
HRESULT CreateWrapperDeviceStack(D3D_DRIVER_TYPE driverType, D3D_FEATURE_LEVEL fl,
                                 REFIID riid, void** ppDevice);
