$ErrorActionPreference = 'Stop'
try {
  $test = "$env:USERPROFILE\Desktop\dllproxy-test"
  # restore DXVK 3.2.1 (2.3 failed to even log)
  Copy-Item "$test\d3d11.dll.321" "$test\d3d11.dll" -Force
  Copy-Item "$test\dxgi.dll.321"  "$test\dxgi.dll"  -Force
  Remove-Item "$test\d3d11.dll.321","$test\dxgi.dll.321" -Force -ErrorAction SilentlyContinue
  Remove-Item "$test\dx11_sampler*.log" -Force -ErrorAction SilentlyContinue
  'RESTORED 3.2.1' | Out-File "$env:TEMP\dxvkrestore.result"
} catch {
  $_.Exception.Message | Out-File "$env:TEMP\dxvkrestore.result"
}
