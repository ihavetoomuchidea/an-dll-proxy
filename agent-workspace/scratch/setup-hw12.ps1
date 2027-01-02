$ErrorActionPreference = 'Stop'
try {
  $root = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace'
  $g = Join-Path $root 'Binaries\Win64'
  $src = "$env:TEMP\sp-consolidated"

  # d3d12 proxy: passthrough mode (no wrapper translation, no WARP force, no clamps).
  # The engine gets the REAL hardware D3D12 device - exactly what dx12_stress proved
  # renders at 60fps (FL 11_0, Intel Broadwell driver).
  Copy-Item "$src\d3d12.dll"     (Join-Path $g 'd3d12.dll')     -Force
  Copy-Item "$src\D3D12Core.dll" (Join-Path $g 'D3D12Core.dll') -Force
  Copy-Item "$src\D3D12Core.dll" (Join-Path $g 'D3D12\D3D12Core.dll') -Force

  @'
[d3d12_proxy]
LogLevel=2
; Pure passthrough: real hardware device, real caps (FL11_0/SM5.1 on Broadwell).
; ForceWARP must stay 0 - WARP device-removes at first Present on this machine.
ForceWARP=0
UseD3D12On11=0
ClampFeatureLevel=0
ClampShaderModel=0
ClampOptions=0
DisableDebugLayer=1
'@ | Set-Content (Join-Path $g 'd3d12_proxy.ini') -Encoding ASCII

  # keep the d3d11 proxy OUT of the exe dir for this test: if the engine stays on D3D12
  # it is not needed; if it falls back we WANT to see the real caps in the d3d12 log first.
  Remove-Item (Join-Path $g 'd3d11.dll') -Force -ErrorAction SilentlyContinue

  # Engine.ini: DX12 RHI
  $ini = Join-Path $root 'Saved\Config\Windows\Engine.ini'
  $c = Get-Content $ini -Raw
  $c = $c -replace 'DefaultGraphicsRHI=DefaultGraphicsRHI_\w+', 'DefaultGraphicsRHI=DefaultGraphicsRHI_DX12'
  Set-Content $ini -Value $c -Encoding UTF8

  Remove-Item (Join-Path $g 'd3d12_proxy.log') -Force -ErrorAction SilentlyContinue
  Remove-Item "$env:LOCALAPPDATA\d3d12_proxy.log" -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d11_proxy-crash.log') -Force -ErrorAction SilentlyContinue
  'HW-D3D12 PASSTHROUGH READY' | Out-File "$env:TEMP\hw12.result"
} catch {
  $_.Exception.Message | Out-File "$env:TEMP\hw12.result"
}
