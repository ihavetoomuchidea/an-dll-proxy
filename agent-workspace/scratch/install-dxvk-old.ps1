$ErrorActionPreference = 'Stop'
try {
  $test = "$env:USERPROFILE\Desktop\dllproxy-test"
  $src = Get-ChildItem "$env:TEMP\dxvk-old" -Recurse -Filter 'd3d11.dll' | Where-Object { $_.FullName -match 'x64' } | Select -First 1
  $src2 = Get-ChildItem "$env:TEMP\dxvk-old" -Recurse -Filter 'dxgi.dll' | Where-Object { $_.FullName -match 'x64' } | Select -First 1
  # keep the 3.2.1 versions aside; install 2.3 as the active dlls
  Copy-Item "$test\d3d11.dll" "$test\d3d11.dll.321" -Force -ErrorAction SilentlyContinue
  Copy-Item "$test\dxgi.dll"  "$test\dxgi.dll.321"  -Force -ErrorAction SilentlyContinue
  Copy-Item $src.FullName "$test\d3d11.dll" -Force
  Copy-Item $src2.FullName "$test\dxgi.dll" -Force
  Remove-Item "$test\dx11_sampler*.log" -Force -ErrorAction SilentlyContinue
  'DXVK 2.3 INSTALLED' | Out-File "$env:TEMP\dxvkold.result"
} catch {
  $_.Exception.Message | Out-File "$env:TEMP\dxvkold.result"
}
