$ErrorActionPreference = 'Stop'
try {
  $root = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace'
  $g = Join-Path $root 'Binaries\Win64'
  $src = "$env:TEMP\dxvk\dxvk-3.2.1\x64"

  # 1) Engine.ini: explicit DX11 RHI (the DXVK d3d11 serves it over Vulkan)
  $ini = Join-Path $root 'Saved\Config\Windows\Engine.ini'
  $c = Get-Content $ini -Raw
  $c = $c -replace 'DefaultGraphicsRHI=DefaultGraphicsRHI_Vulkan', 'DefaultGraphicsRHI=DefaultGraphicsRHI_DX11'
  Set-Content $ini -Value $c -Encoding UTF8

  # 2) install DXVK x64 d3d11 + dxgi into the game dir
  Copy-Item "$src\d3d11.dll" (Join-Path $g 'd3d11.dll') -Force
  Copy-Item "$src\dxgi.dll"  (Join-Path $g 'dxgi.dll')  -Force

  # 3) clean diagnostics
  Remove-Item (Join-Path $g 'd3d11_proxy.ini') -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d11_proxy-crash.log') -Force -ErrorAction SilentlyContinue
  Remove-Item "$env:LOCALAPPDATA\d3d11_proxy-crash.log" -Force -ErrorAction SilentlyContinue
  'DXVK INSTALLED' | Out-File "$env:TEMP\dxvkinstall.result"
} catch {
  $_.Exception.Message | Out-File "$env:TEMP\dxvkinstall.result"
}
