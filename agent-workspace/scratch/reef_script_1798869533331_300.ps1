cd c:/Users/SnyX/Downloads/dllproxy
git add -A src_d3d11
git -c user.name="SnyX" -c user.email="snyx@users.noreply.github.com" commit -q -m "CRITICAL masquerade fix: GetDesc is vtable slot 8, not 9 - slot 9 is an internal entry so real GetDesc was never intercepted (engine saw translated format = format-mismatch fatal)"
git push origin main 2>&1 | Out-String
$h=@{'User-Agent'='ps'}
Start-Sleep -Seconds 40
$sha=(git rev-parse --short HEAD); Write-Host "head=$sha"
$run=$null
for ($k=0; $k -lt 30; $k++) {
  try {
    $r = Invoke-RestMethod -Uri "https://api.github.com/repos/ihavetoomuchidea/an-dll-proxy/actions/runs?per_page=3" -Headers $h
    $run = $r.workflow_runs | Where-Object { $_.head_sha.StartsWith($sha) } | Select-Object -First 1
    if ($run) { break }
  } catch { }
  Start-Sleep -Seconds 20
}
if ($run) {
  for ($i=0; $i -lt 60; $i++) {
    if ($run.status -eq 'completed') { break }
    Start-Sleep -Seconds 15
    $run = Invoke-RestMethod -Uri "https://api.github.com/repos/ihavetoomuchidea/an-dll-proxy/actions/runs/$($run.id)" -Headers $h
  }
  "BUILD: $($run.status)/$($run.conclusion) run=$($run.id)"
  if ($run.conclusion -eq 'success') {
    $cred = "protocol=https`nhost=github.com`n`n" | git credential fill 2>$null
    $tok = ($cred -split "`n" | Where-Object { $_ -like 'password=*' }) -replace '^password=',''
    $a = Invoke-RestMethod -Uri "https://api.github.com/repos/ihavetoomuchidea/an-dll-proxy/actions/runs/$($run.id)/artifacts" -Headers @{ 'User-Agent'='ps'; 'Authorization'="Bearer $tok" }
    $zip = "$env:TEMP\d3d11-slot8.zip"
    Invoke-WebRequest -UseBasicParsing -Uri $a.artifacts[0].archive_download_url -Headers @{ 'User-Agent'='ps'; 'Authorization'="Bearer $tok" } -OutFile $zip -MaximumRedirection 10
    $src = "$env:TEMP\sp-slot8"; Remove-Item $src -Recurse -Force -ErrorAction SilentlyContinue
    Expand-Archive $zip -DestinationPath $src -Force
    $g = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace\Binaries\Win64'
    foreach ($n in @('SilverPalaceClient-Win64-Shipping','SilverPalaceMonitorGlobal','SilverPalaceLauncherGlobal','rs-launcher')) {
      Get-Process -Name $n -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    }
    Start-Sleep -Seconds 2
    $cl = "$env:TEMP\instslot8.ps1"
    Set-Content $cl -Value @"
`$ErrorActionPreference='Stop'
try {
  Copy-Item '$src\d3d11.dll' '$g\d3d11.dll' -Force
  Remove-Item '$g\d3d11_proxy-crash.log' -ErrorAction SilentlyContinue
  Remove-Item '$env:LOCALAPPDATA\d3d11_proxy-crash.log' -ErrorAction SilentlyContinue
  'SLOT8 FIX INSTALLED' | Out-File '$env:TEMP\instslot8.result'
} catch { `$_.Exception.Message | Out-File '$env:TEMP\instslot8.result' }
"@ -Encoding UTF8
    Start-Process -FilePath 'powershell.exe' -ArgumentList @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$cl") -Verb RunAs -Wait
    Get-Content "$env:TEMP\instslot8.result"
    "hash: $((Get-FileHash "$g\d3d11.dll" -Algorithm SHA256).Hash -eq (Get-FileHash "$src\d3d11.dll" -Algorithm SHA256).Hash)"
  }
}