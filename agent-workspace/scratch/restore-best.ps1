$ErrorActionPreference = 'Stop'
try {
  $root = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace'
  $g = Join-Path $root 'Binaries\Win64'
  $src = "$env:TEMP\sp-consolidated"

  # d3d11 proxy (full repairs, no extra hooks - the proven-deepest config)
  Copy-Item "$src\d3d11.dll"      (Join-Path $g 'd3d11.dll')      -Force
  Copy-Item "$src\d3d11_proxy.ini" (Join-Path $g 'd3d11_proxy.ini') -Force

  # remove everything else (no d3d12 wrapper, no DXVK)
  Remove-Item (Join-Path $g 'd3d12.dll')      -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'D3D12Core.dll')  -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d12_proxy.ini') -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d12_proxy.log') -Force -ErrorAction SilentlyContinue

  # ini: minimal proven config
  @'
[d3d12_proxy]
LogLevel=2
ClampFeatureLevel=1
MaxFeatureLevel=11_1
D3D11InjectUavOnStructuredBuffers=1
D3D11FixRawViewStride=1
D3D11InjectUavOnTextures=0
D3D11TranslateBgraUav=1
D3D11DisableVtableHook=0
D3D11ExtraHooks=0
LogFormatSupport=0
ForceWARP=0
'@ | Set-Content (Join-Path $g 'd3d11_proxy.ini') -Encoding ASCII

  # Engine.ini back to DX11
  $ini = Join-Path $root 'Saved\Config\Windows\Engine.ini'
  $c = Get-Content $ini -Raw
  $c = $c -replace 'DefaultGraphicsRHI=DefaultGraphicsRHI_\w+', 'DefaultGraphicsRHI=DefaultGraphicsRHI_DX11'
  Set-Content $ini -Value $c -Encoding UTF8

  Remove-Item (Join-Path $g 'd3d11_proxy-crash.log') -Force -ErrorAction SilentlyContinue
  Remove-Item "$env:LOCALAPPDATA\d3d11_proxy-crash.log" -Force -ErrorAction SilentlyContinue
  'BEST-CONFIG RESTORED' | Out-File "$env:TEMP\bestconfig.result"
} catch {
  $_.Exception.Message | Out-File "$env:TEMP\bestconfig.result"
}
