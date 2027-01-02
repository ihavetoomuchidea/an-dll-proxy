$ErrorActionPreference = 'Stop'
try {
  $root = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace'
  $g = Join-Path $root 'Binaries\Win64'
  $src = "$env:TEMP\sp-consolidated"

  # 1) remove DXVK dlls (ACE flags them; WARP path needs none)
  Remove-Item (Join-Path $g 'd3d11.dll') -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'dxgi.dll')  -Force -ErrorAction SilentlyContinue

  # 2) install the d3d12 proxy at root + block the Agility SDK path
  Copy-Item "$src\d3d12.dll"      (Join-Path $g 'd3d12.dll')      -Force
  Copy-Item "$src\D3D12Core.dll"  (Join-Path $g 'D3D12Core.dll')  -Force
  Copy-Item "$src\D3D12Core.dll"  (Join-Path $g 'D3D12\D3D12Core.dll') -Force

  # 3) ini: force WARP, report REAL WARP caps (12_1 / SM6.7), no clamp
  @'
[d3d12_proxy]
LogLevel=2
ForceWARP=1
ClampFeatureLevel=0
MaxFeatureLevel=12_2
DisableDebugLayer=1
UseD3D12On11=0
'@ | Set-Content (Join-Path $g 'd3d12_proxy.ini') -Encoding ASCII

  # 4) Engine.ini: D3D12 RHI
  $ini = Join-Path $root 'Saved\Config\Windows\Engine.ini'
  $c = Get-Content $ini -Raw
  if ($c -match 'DefaultGraphicsRHI=DefaultGraphicsRHI_\w+') {
    $c = $c -replace 'DefaultGraphicsRHI=DefaultGraphicsRHI_\w+', 'DefaultGraphicsRHI=DefaultGraphicsRHI_DX12'
  } else {
    $c = $c -replace '\[SystemSettings\]', "[`/Script`/WindowsTargetPlatform.WindowsTargetSettings]`nDefaultGraphicsRHI=DefaultGraphicsRHI_DX12`n`n[SystemSettings]"
  }
  Set-Content $ini -Value $c -Encoding UTF8

  Remove-Item (Join-Path $g 'd3d12_proxy.log') -Force -ErrorAction SilentlyContinue
  Remove-Item "$env:LOCALAPPDATA\d3d12_proxy.log" -Force -ErrorAction SilentlyContinue
  'WARP D3D12 SETUP DONE' | Out-File "$env:TEMP\warpsetup.result"
} catch {
  $_.Exception.Message | Out-File "$env:TEMP\warpsetup.result"
}
