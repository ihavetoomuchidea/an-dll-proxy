$ErrorActionPreference = 'Stop'
try {
  $root = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace'
  $g = Join-Path $root 'Binaries\Win64'

  # 1) Engine.ini: switch to the Vulkan RHI (keep DX11 line as a commented fallback)
  $ini = Join-Path $root 'Saved\Config\Windows\Engine.ini'
  $c = Get-Content $ini -Raw
  $c = $c.Replace('DefaultGraphicsRHI=DefaultGraphicsRHI_DX11',
"; Switched to the Vulkan RHI: the machine has a working Vulkan 1.3 driver (Intel HasVK/Mesa)," + [char]10 +
"; the engine ships the VulkanRHI module, and Vulkan has no BGRA-UAV restriction at all." + [char]10 +
"DefaultGraphicsRHI=DefaultGraphicsRHI_Vulkan" + [char]10 +
"; Fallback if Vulkan fails: DefaultGraphicsRHI=DefaultGraphicsRHI_DX11 (needs the d3d11 proxy)")
  Set-Content $ini -Value $c -Encoding UTF8

  # 2) remove ALL proxy dlls from the exe dir so ACE sees a clean game (Vulkan needs none)
  Remove-Item (Join-Path $g 'd3d12.dll')       -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'D3D12Core.dll')   -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d11.dll')       -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d12_proxy.ini') -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d11_proxy.ini') -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d12_proxy.log') -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $g 'd3d11_proxy-crash.log') -Force -ErrorAction SilentlyContinue
  Remove-Item "$env:LOCALAPPDATA\d3d11_proxy-crash.log" -Force -ErrorAction SilentlyContinue
  'VULKAN SWITCHED + EXE DIR CLEANED' | Out-File "$env:TEMP\vulkanSwitch.result"
} catch {
  $_.Exception.Message | Out-File "$env:TEMP\vulkanSwitch.result"
}
