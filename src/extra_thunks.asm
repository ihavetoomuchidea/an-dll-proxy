; Universal ABI-agnostic forwarders for extra system d3d12.dll exports.
; Each thunk tail-jumps straight to the resolved function in the real DLL,
; so registers, stack and floating-point arguments are untouched.

EXTERN g_pfnD3D12CoreCreateLayeredDevice:QWORD
EXTERN g_pfnD3D12CoreGetLayeredDeviceSize:QWORD
EXTERN g_pfnD3D12CoreRegisterLayers:QWORD
EXTERN g_pfnD3D12DeviceRemovedExtendedData:QWORD
EXTERN g_pfnD3D12PIXEventsReplaceBlock:QWORD
EXTERN g_pfnD3D12PIXGetThreadInfo:QWORD
EXTERN g_pfnD3D12PIXNotifyWakeFromFenceSignal:QWORD
EXTERN g_pfnD3D12PIXReportCounter:QWORD
EXTERN g_pfnGetBehaviorValue:QWORD
EXTERN g_pfnSetAppCompatStringPointer:QWORD

PUBLIC NullStub
PUBLIC Thunk_D3D12CoreCreateLayeredDevice
PUBLIC Thunk_D3D12CoreGetLayeredDeviceSize
PUBLIC Thunk_D3D12CoreRegisterLayers
PUBLIC Thunk_D3D12DeviceRemovedExtendedData
PUBLIC Thunk_D3D12PIXEventsReplaceBlock
PUBLIC Thunk_D3D12PIXGetThreadInfo
PUBLIC Thunk_D3D12PIXNotifyWakeFromFenceSignal
PUBLIC Thunk_D3D12PIXReportCounter
PUBLIC Thunk_GetBehaviorValue
PUBLIC Thunk_SetAppCompatStringPointer

.CODE

NullStub PROC
    mov eax, 80004001h          ; E_NOTIMPL
    ret
NullStub ENDP

Thunk_D3D12CoreCreateLayeredDevice PROC
    jmp qword ptr [g_pfnD3D12CoreCreateLayeredDevice]
Thunk_D3D12CoreCreateLayeredDevice ENDP

Thunk_D3D12CoreGetLayeredDeviceSize PROC
    jmp qword ptr [g_pfnD3D12CoreGetLayeredDeviceSize]
Thunk_D3D12CoreGetLayeredDeviceSize ENDP

Thunk_D3D12CoreRegisterLayers PROC
    jmp qword ptr [g_pfnD3D12CoreRegisterLayers]
Thunk_D3D12CoreRegisterLayers ENDP

Thunk_D3D12DeviceRemovedExtendedData PROC
    jmp qword ptr [g_pfnD3D12DeviceRemovedExtendedData]
Thunk_D3D12DeviceRemovedExtendedData ENDP

Thunk_D3D12PIXEventsReplaceBlock PROC
    jmp qword ptr [g_pfnD3D12PIXEventsReplaceBlock]
Thunk_D3D12PIXEventsReplaceBlock ENDP

Thunk_D3D12PIXGetThreadInfo PROC
    jmp qword ptr [g_pfnD3D12PIXGetThreadInfo]
Thunk_D3D12PIXGetThreadInfo ENDP

Thunk_D3D12PIXNotifyWakeFromFenceSignal PROC
    jmp qword ptr [g_pfnD3D12PIXNotifyWakeFromFenceSignal]
Thunk_D3D12PIXNotifyWakeFromFenceSignal ENDP

Thunk_D3D12PIXReportCounter PROC
    jmp qword ptr [g_pfnD3D12PIXReportCounter]
Thunk_D3D12PIXReportCounter ENDP

Thunk_GetBehaviorValue PROC
    jmp qword ptr [g_pfnGetBehaviorValue]
Thunk_GetBehaviorValue ENDP

Thunk_SetAppCompatStringPointer PROC
    jmp qword ptr [g_pfnSetAppCompatStringPointer]
Thunk_SetAppCompatStringPointer ENDP

END

