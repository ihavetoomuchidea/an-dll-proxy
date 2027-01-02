// ID3D11DeviceContext hook: records the engine's GPU submission calls into the call
// trace ring. The device-side hooks only see resource creation; the crash at hand
// happens after init, so the last context call before the fault is the evidence that
// names where the engine dies (a Draw, a Map, a Present-side flush, or nothing at all -
// which would mean the fault never goes through D3D11).
//
// Only the immediate context returned by D3D11CreateDevice(AndSwapChain) is hooked.
// Deferred contexts are rare in UE RHI init and can be added the same way later.
#pragma once

struct ID3D11DeviceContext;

void InstallContextHook(ID3D11DeviceContext* context);
