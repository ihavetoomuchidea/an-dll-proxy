$ErrorActionPreference = 'Stop'
try {
  $root = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace'
  $g = Join-Path $root 'Binaries\Win64'
  $src = "$env:TEMP\sp-consolidated"

  # d3d12 proxy (routes D3D12CreateDevice to WARP when ForceWARP=1)
  Copy-Item "$src\d3d12.dll"     (Join-Path $g 'd3d12.dll')     -Force
  Copy-Item "$src\D3D12Core.dll" (Join-Path $g 'D3D12Core.dll') -Force
  Copy-Item "$src\D3D12Core.dll" (Join-Path $g 'D3D12\D3D12Core.dll') -Force

  @'
[d3d12_proxy]
LogLevel=2
; WARP FL12_1 = the only path with real SM6.7 on this machine (dx12_rotating: 60fps survived).
; Clamps MUST stay off: the engine rejects a FL12 device reporting SM5.1.
ForceWARP=1
UseD3D12On11=0
ClampFeatureLevel=0
ClampShaderModel=0
ClampOptions=0
DisableDebugLayer=1
'@ | Set-Content (Join-Path $g 'd3d12_proxy.ini') -Encoding ASCII

  # no d3d11 proxy in the exe dir: if the engine stays on D3D12 it is not needed,
  # and its absence proves which RHI the engine actually picked.
  Remove-Item (Join-Path $g 'd3d11.dll') -Force -ErrorAction SilentlyContinue

  $ini = Join-Path $root 'Saved\Config\Windows\Engine.ini'
  $c = Get-Content $ini -Raw
  $c = $c -replace 'DefaultGraphicsRHI=DefaultGraphicsRHI_\w+', 'DefaultGraphicsRHI=DefaultGraphicsRHI_DX12'
  Set-Content $ini -Value $c -Encoding UTF8

  Remove-Item (Join-Path $g 'd3d12_proxy.log') -Force -ErrorAction SilentlyContinue
  Remove-Item "$env:LOCALAPPDATA\d3d12_proxy.log" -Force -ErrorAction SilentlyContinue
  'WARP-12_1 GAME SETUP READY' | Out-File "$env:TEMP\w12.result"
} catch {
  $_.Exception.Message | Out-File "$env:TEMP\w12.result"
}
