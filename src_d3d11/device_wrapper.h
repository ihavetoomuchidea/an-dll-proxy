// ACE-safe device wrapper: returns a heap COM object that forwards to the real device,
// translating BGRA UAV-into-RGBA. Never touches the system d3d11.dll.
#pragma once

struct ID3D11Device;

// Wraps *ppDevice (a real ID3D11Device) in a translating heap wrapper and replaces
// *ppDevice with it. Call once per created device, right after D3D11CreateDevice.
void InstallDeviceWrapper(ID3D11Device** ppDevice);
