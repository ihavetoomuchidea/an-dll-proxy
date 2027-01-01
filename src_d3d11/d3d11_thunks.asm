; GENERATED - do not edit by hand.
; ABI-agnostic forwarders for every system d3d11.dll export that the proxy does not
; wrap itself. Each thunk tail-jumps to the resolved real function, so integer
; registers, XMM arguments and the stack are left untouched.

EXTERN g_pfnCreateDirect3D11DeviceFromDXGIDevice:QWORD
EXTERN g_pfnCreateDirect3D11SurfaceFromDXGISurface:QWORD
EXTERN g_pfnD3D11CoreCreateDevice:QWORD
EXTERN g_pfnD3D11CoreCreateLayeredDevice:QWORD
EXTERN g_pfnD3D11CoreGetLayeredDeviceSize:QWORD
EXTERN g_pfnD3D11CoreRegisterLayers:QWORD
EXTERN g_pfnD3D11CreateDeviceForD3D12:QWORD
EXTERN g_pfnD3D11On12CreateDevice:QWORD
EXTERN g_pfnD3DKMTCloseAdapter:QWORD
EXTERN g_pfnD3DKMTCreateAllocation:QWORD
EXTERN g_pfnD3DKMTCreateContext:QWORD
EXTERN g_pfnD3DKMTCreateDevice:QWORD
EXTERN g_pfnD3DKMTCreateSynchronizationObject:QWORD
EXTERN g_pfnD3DKMTDestroyAllocation:QWORD
EXTERN g_pfnD3DKMTDestroyContext:QWORD
EXTERN g_pfnD3DKMTDestroyDevice:QWORD
EXTERN g_pfnD3DKMTDestroySynchronizationObject:QWORD
EXTERN g_pfnD3DKMTEscape:QWORD
EXTERN g_pfnD3DKMTGetContextSchedulingPriority:QWORD
EXTERN g_pfnD3DKMTGetDeviceState:QWORD
EXTERN g_pfnD3DKMTGetDisplayModeList:QWORD
EXTERN g_pfnD3DKMTGetMultisampleMethodList:QWORD
EXTERN g_pfnD3DKMTGetRuntimeData:QWORD
EXTERN g_pfnD3DKMTGetSharedPrimaryHandle:QWORD
EXTERN g_pfnD3DKMTLock:QWORD
EXTERN g_pfnD3DKMTOpenAdapterFromHdc:QWORD
EXTERN g_pfnD3DKMTOpenResource:QWORD
EXTERN g_pfnD3DKMTPresent:QWORD
EXTERN g_pfnD3DKMTQueryAdapterInfo:QWORD
EXTERN g_pfnD3DKMTQueryAllocationResidency:QWORD
EXTERN g_pfnD3DKMTQueryResourceInfo:QWORD
EXTERN g_pfnD3DKMTRender:QWORD
EXTERN g_pfnD3DKMTSetAllocationPriority:QWORD
EXTERN g_pfnD3DKMTSetContextSchedulingPriority:QWORD
EXTERN g_pfnD3DKMTSetDisplayMode:QWORD
EXTERN g_pfnD3DKMTSetDisplayPrivateDriverFormat:QWORD
EXTERN g_pfnD3DKMTSetGammaRamp:QWORD
EXTERN g_pfnD3DKMTSetVidPnSourceOwner:QWORD
EXTERN g_pfnD3DKMTUnlock:QWORD
EXTERN g_pfnD3DKMTWaitForSynchronizationObject:QWORD
EXTERN g_pfnD3DKMTWaitForVerticalBlankEvent:QWORD
EXTERN g_pfnD3DPerformance_BeginEvent:QWORD
EXTERN g_pfnD3DPerformance_EndEvent:QWORD
EXTERN g_pfnD3DPerformance_GetStatus:QWORD
EXTERN g_pfnD3DPerformance_SetMarker:QWORD
EXTERN g_pfnEnableFeatureLevelUpgrade:QWORD
EXTERN g_pfnOpenAdapter10:QWORD
EXTERN g_pfnOpenAdapter10_2:QWORD

PUBLIC Thunk_CreateDirect3D11DeviceFromDXGIDevice
PUBLIC Thunk_CreateDirect3D11SurfaceFromDXGISurface
PUBLIC Thunk_D3D11CoreCreateDevice
PUBLIC Thunk_D3D11CoreCreateLayeredDevice
PUBLIC Thunk_D3D11CoreGetLayeredDeviceSize
PUBLIC Thunk_D3D11CoreRegisterLayers
PUBLIC Thunk_D3D11CreateDeviceForD3D12
PUBLIC Thunk_D3D11On12CreateDevice
PUBLIC Thunk_D3DKMTCloseAdapter
PUBLIC Thunk_D3DKMTCreateAllocation
PUBLIC Thunk_D3DKMTCreateContext
PUBLIC Thunk_D3DKMTCreateDevice
PUBLIC Thunk_D3DKMTCreateSynchronizationObject
PUBLIC Thunk_D3DKMTDestroyAllocation
PUBLIC Thunk_D3DKMTDestroyContext
PUBLIC Thunk_D3DKMTDestroyDevice
PUBLIC Thunk_D3DKMTDestroySynchronizationObject
PUBLIC Thunk_D3DKMTEscape
PUBLIC Thunk_D3DKMTGetContextSchedulingPriority
PUBLIC Thunk_D3DKMTGetDeviceState
PUBLIC Thunk_D3DKMTGetDisplayModeList
PUBLIC Thunk_D3DKMTGetMultisampleMethodList
PUBLIC Thunk_D3DKMTGetRuntimeData
PUBLIC Thunk_D3DKMTGetSharedPrimaryHandle
PUBLIC Thunk_D3DKMTLock
PUBLIC Thunk_D3DKMTOpenAdapterFromHdc
PUBLIC Thunk_D3DKMTOpenResource
PUBLIC Thunk_D3DKMTPresent
PUBLIC Thunk_D3DKMTQueryAdapterInfo
PUBLIC Thunk_D3DKMTQueryAllocationResidency
PUBLIC Thunk_D3DKMTQueryResourceInfo
PUBLIC Thunk_D3DKMTRender
PUBLIC Thunk_D3DKMTSetAllocationPriority
PUBLIC Thunk_D3DKMTSetContextSchedulingPriority
PUBLIC Thunk_D3DKMTSetDisplayMode
PUBLIC Thunk_D3DKMTSetDisplayPrivateDriverFormat
PUBLIC Thunk_D3DKMTSetGammaRamp
PUBLIC Thunk_D3DKMTSetVidPnSourceOwner
PUBLIC Thunk_D3DKMTUnlock
PUBLIC Thunk_D3DKMTWaitForSynchronizationObject
PUBLIC Thunk_D3DKMTWaitForVerticalBlankEvent
PUBLIC Thunk_D3DPerformance_BeginEvent
PUBLIC Thunk_D3DPerformance_EndEvent
PUBLIC Thunk_D3DPerformance_GetStatus
PUBLIC Thunk_D3DPerformance_SetMarker
PUBLIC Thunk_EnableFeatureLevelUpgrade
PUBLIC Thunk_OpenAdapter10
PUBLIC Thunk_OpenAdapter10_2

.CODE

Thunk_CreateDirect3D11DeviceFromDXGIDevice PROC
    jmp qword ptr [g_pfnCreateDirect3D11DeviceFromDXGIDevice]
Thunk_CreateDirect3D11DeviceFromDXGIDevice ENDP

Thunk_CreateDirect3D11SurfaceFromDXGISurface PROC
    jmp qword ptr [g_pfnCreateDirect3D11SurfaceFromDXGISurface]
Thunk_CreateDirect3D11SurfaceFromDXGISurface ENDP

Thunk_D3D11CoreCreateDevice PROC
    jmp qword ptr [g_pfnD3D11CoreCreateDevice]
Thunk_D3D11CoreCreateDevice ENDP

Thunk_D3D11CoreCreateLayeredDevice PROC
    jmp qword ptr [g_pfnD3D11CoreCreateLayeredDevice]
Thunk_D3D11CoreCreateLayeredDevice ENDP

Thunk_D3D11CoreGetLayeredDeviceSize PROC
    jmp qword ptr [g_pfnD3D11CoreGetLayeredDeviceSize]
Thunk_D3D11CoreGetLayeredDeviceSize ENDP

Thunk_D3D11CoreRegisterLayers PROC
    jmp qword ptr [g_pfnD3D11CoreRegisterLayers]
Thunk_D3D11CoreRegisterLayers ENDP

Thunk_D3D11CreateDeviceForD3D12 PROC
    jmp qword ptr [g_pfnD3D11CreateDeviceForD3D12]
Thunk_D3D11CreateDeviceForD3D12 ENDP

Thunk_D3D11On12CreateDevice PROC
    jmp qword ptr [g_pfnD3D11On12CreateDevice]
Thunk_D3D11On12CreateDevice ENDP

Thunk_D3DKMTCloseAdapter PROC
    jmp qword ptr [g_pfnD3DKMTCloseAdapter]
Thunk_D3DKMTCloseAdapter ENDP

Thunk_D3DKMTCreateAllocation PROC
    jmp qword ptr [g_pfnD3DKMTCreateAllocation]
Thunk_D3DKMTCreateAllocation ENDP

Thunk_D3DKMTCreateContext PROC
    jmp qword ptr [g_pfnD3DKMTCreateContext]
Thunk_D3DKMTCreateContext ENDP

Thunk_D3DKMTCreateDevice PROC
    jmp qword ptr [g_pfnD3DKMTCreateDevice]
Thunk_D3DKMTCreateDevice ENDP

Thunk_D3DKMTCreateSynchronizationObject PROC
    jmp qword ptr [g_pfnD3DKMTCreateSynchronizationObject]
Thunk_D3DKMTCreateSynchronizationObject ENDP

Thunk_D3DKMTDestroyAllocation PROC
    jmp qword ptr [g_pfnD3DKMTDestroyAllocation]
Thunk_D3DKMTDestroyAllocation ENDP

Thunk_D3DKMTDestroyContext PROC
    jmp qword ptr [g_pfnD3DKMTDestroyContext]
Thunk_D3DKMTDestroyContext ENDP

Thunk_D3DKMTDestroyDevice PROC
    jmp qword ptr [g_pfnD3DKMTDestroyDevice]
Thunk_D3DKMTDestroyDevice ENDP

Thunk_D3DKMTDestroySynchronizationObject PROC
    jmp qword ptr [g_pfnD3DKMTDestroySynchronizationObject]
Thunk_D3DKMTDestroySynchronizationObject ENDP

Thunk_D3DKMTEscape PROC
    jmp qword ptr [g_pfnD3DKMTEscape]
Thunk_D3DKMTEscape ENDP

Thunk_D3DKMTGetContextSchedulingPriority PROC
    jmp qword ptr [g_pfnD3DKMTGetContextSchedulingPriority]
Thunk_D3DKMTGetContextSchedulingPriority ENDP

Thunk_D3DKMTGetDeviceState PROC
    jmp qword ptr [g_pfnD3DKMTGetDeviceState]
Thunk_D3DKMTGetDeviceState ENDP

Thunk_D3DKMTGetDisplayModeList PROC
    jmp qword ptr [g_pfnD3DKMTGetDisplayModeList]
Thunk_D3DKMTGetDisplayModeList ENDP

Thunk_D3DKMTGetMultisampleMethodList PROC
    jmp qword ptr [g_pfnD3DKMTGetMultisampleMethodList]
Thunk_D3DKMTGetMultisampleMethodList ENDP

Thunk_D3DKMTGetRuntimeData PROC
    jmp qword ptr [g_pfnD3DKMTGetRuntimeData]
Thunk_D3DKMTGetRuntimeData ENDP

Thunk_D3DKMTGetSharedPrimaryHandle PROC
    jmp qword ptr [g_pfnD3DKMTGetSharedPrimaryHandle]
Thunk_D3DKMTGetSharedPrimaryHandle ENDP

Thunk_D3DKMTLock PROC
    jmp qword ptr [g_pfnD3DKMTLock]
Thunk_D3DKMTLock ENDP

Thunk_D3DKMTOpenAdapterFromHdc PROC
    jmp qword ptr [g_pfnD3DKMTOpenAdapterFromHdc]
Thunk_D3DKMTOpenAdapterFromHdc ENDP

Thunk_D3DKMTOpenResource PROC
    jmp qword ptr [g_pfnD3DKMTOpenResource]
Thunk_D3DKMTOpenResource ENDP

Thunk_D3DKMTPresent PROC
    jmp qword ptr [g_pfnD3DKMTPresent]
Thunk_D3DKMTPresent ENDP

Thunk_D3DKMTQueryAdapterInfo PROC
    jmp qword ptr [g_pfnD3DKMTQueryAdapterInfo]
Thunk_D3DKMTQueryAdapterInfo ENDP

Thunk_D3DKMTQueryAllocationResidency PROC
    jmp qword ptr [g_pfnD3DKMTQueryAllocationResidency]
Thunk_D3DKMTQueryAllocationResidency ENDP

Thunk_D3DKMTQueryResourceInfo PROC
    jmp qword ptr [g_pfnD3DKMTQueryResourceInfo]
Thunk_D3DKMTQueryResourceInfo ENDP

Thunk_D3DKMTRender PROC
    jmp qword ptr [g_pfnD3DKMTRender]
Thunk_D3DKMTRender ENDP

Thunk_D3DKMTSetAllocationPriority PROC
    jmp qword ptr [g_pfnD3DKMTSetAllocationPriority]
Thunk_D3DKMTSetAllocationPriority ENDP

Thunk_D3DKMTSetContextSchedulingPriority PROC
    jmp qword ptr [g_pfnD3DKMTSetContextSchedulingPriority]
Thunk_D3DKMTSetContextSchedulingPriority ENDP

Thunk_D3DKMTSetDisplayMode PROC
    jmp qword ptr [g_pfnD3DKMTSetDisplayMode]
Thunk_D3DKMTSetDisplayMode ENDP

Thunk_D3DKMTSetDisplayPrivateDriverFormat PROC
    jmp qword ptr [g_pfnD3DKMTSetDisplayPrivateDriverFormat]
Thunk_D3DKMTSetDisplayPrivateDriverFormat ENDP

Thunk_D3DKMTSetGammaRamp PROC
    jmp qword ptr [g_pfnD3DKMTSetGammaRamp]
Thunk_D3DKMTSetGammaRamp ENDP

Thunk_D3DKMTSetVidPnSourceOwner PROC
    jmp qword ptr [g_pfnD3DKMTSetVidPnSourceOwner]
Thunk_D3DKMTSetVidPnSourceOwner ENDP

Thunk_D3DKMTUnlock PROC
    jmp qword ptr [g_pfnD3DKMTUnlock]
Thunk_D3DKMTUnlock ENDP

Thunk_D3DKMTWaitForSynchronizationObject PROC
    jmp qword ptr [g_pfnD3DKMTWaitForSynchronizationObject]
Thunk_D3DKMTWaitForSynchronizationObject ENDP

Thunk_D3DKMTWaitForVerticalBlankEvent PROC
    jmp qword ptr [g_pfnD3DKMTWaitForVerticalBlankEvent]
Thunk_D3DKMTWaitForVerticalBlankEvent ENDP

Thunk_D3DPerformance_BeginEvent PROC
    jmp qword ptr [g_pfnD3DPerformance_BeginEvent]
Thunk_D3DPerformance_BeginEvent ENDP

Thunk_D3DPerformance_EndEvent PROC
    jmp qword ptr [g_pfnD3DPerformance_EndEvent]
Thunk_D3DPerformance_EndEvent ENDP

Thunk_D3DPerformance_GetStatus PROC
    jmp qword ptr [g_pfnD3DPerformance_GetStatus]
Thunk_D3DPerformance_GetStatus ENDP

Thunk_D3DPerformance_SetMarker PROC
    jmp qword ptr [g_pfnD3DPerformance_SetMarker]
Thunk_D3DPerformance_SetMarker ENDP

Thunk_EnableFeatureLevelUpgrade PROC
    jmp qword ptr [g_pfnEnableFeatureLevelUpgrade]
Thunk_EnableFeatureLevelUpgrade ENDP

Thunk_OpenAdapter10 PROC
    jmp qword ptr [g_pfnOpenAdapter10]
Thunk_OpenAdapter10 ENDP

Thunk_OpenAdapter10_2 PROC
    jmp qword ptr [g_pfnOpenAdapter10_2]
Thunk_OpenAdapter10_2 ENDP

END

