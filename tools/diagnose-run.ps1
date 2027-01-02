# diagnose-run.ps1 - one-shot diagnostic for a UE5 game that exits silently.
#
#   powershell -ExecutionPolicy Bypass -File .\diagnose-run.ps1 -GameRoot "<path>" -Exe "<exe>"
#
# Runs the executable, samples its module table while it is alive, and collects every
# artifact the engine or the proxy produced. Output is a single report that says:
#   * whether the d3d11/UAV path initialised and on which driver
#   * whether the engine ever created a swapchain / presented a frame
#   * the exit code, or that no crash artifact exists at all
#
# Read-only apart from launching the process.

[CmdletBinding()]
param(
    [string]$GameRoot = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace',
    [string]$Exe = 'SilverPalaceClient-Win64-Shipping.exe',
    [int]$SampleSeconds = 45
)

$ErrorActionPreference = 'Continue'
$win64 = Join-Path $GameRoot 'Binaries\Win64'
$exePath = Join-Path $win64 $Exe
$report = [System.Collections.Generic.List[string]]::new()

function Section([string]$t) {
    $report.Add('')
    $report.Add('=== ' + $t + ' ===')
}

Section 'environment'
$report.Add("GameRoot : $GameRoot")
$report.Add("Exe      : $exePath (exists: $(Test-Path -LiteralPath $exePath))")
$report.Add("Time     : $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')")
$os = Get-CimInstance Win32_OperatingSystem
$report.Add("OS       : $($os.Caption) build $($os.BuildNumber)")
$cs = Get-CimInstance Win32_ComputerSystem
$cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
$report.Add("CPU      : $($cpu.Name) ($($cs.NumberOfLogicalProcessors) logical)")
$report.Add("RAM      : $([math]::Round($cs.TotalPhysicalMemory/1GB,1)) GB")
$gpu = Get-CimInstance Win32_VideoController | Select-Object -First 1
$report.Add("GPU      : $($gpu.Name) driver $($gpu.DriverVersion)")

Section 'installed proxies'
foreach ($f in @('d3d11.dll','d3d11_proxy.ini','D3D12\D3D12Core.dll','D3D12\D3D12Core_real.dll')) {
    $p = Join-Path $win64 $f
    if (Test-Path -LiteralPath $p) {
        $i = Get-Item -LiteralPath $p
        $report.Add(('{0,-32} {1,9} bytes  {2}' -f $f, $i.Length, $i.LastWriteTime))
    } else {
        $report.Add(('{0,-32} absent' -f $f))
    }
}
$ini = Join-Path $win64 'd3d11_proxy.ini'
if (Test-Path -LiteralPath $ini) {
    $report.Add('--- d3d11_proxy.ini effective settings ---')
    Get-Content -LiteralPath $ini | Where-Object { $_ -match '^\s*[A-Za-z]' } | ForEach-Object { $report.Add('  ' + $_) }
}
$engIni = Join-Path $GameRoot 'Saved\Config\Windows\Engine.ini'
if (Test-Path -LiteralPath $engIni) {
    $report.Add('--- Engine.ini RHI/scalability ---')
    Get-Content -LiteralPath $engIni |
        Where-Object { $_ -match 'DefaultGraphicsRHI|ScreenPercentage|Lumen|Nanite|Shadow.Virtual' } |
        ForEach-Object { $report.Add('  ' + $_) }
}

# Snapshot log mtimes before the run so "produced by this run" is measurable.
Section 'pre-run snapshot'
$watch = @(
    (Join-Path $win64 'd3d11_proxy.log'),
    (Join-Path $env:LOCALAPPDATA 'd3d11_proxy.log'),
    (Join-Path $GameRoot 'Saved\Logs'),
    (Join-Path $GameRoot 'Saved\Crashes'),
    (Join-Path $GameRoot 'Saved\Logs\com.happyelemets.sdk.logs')
)
foreach ($w in $watch) {
    if (Test-Path -LiteralPath $w) {
        $i = Get-Item -LiteralPath $w
        $report.Add(('{0,-70} {1}' -f $w, $i.LastWriteTime))
    } else {
        $report.Add(('{0,-70} absent' -f $w))
    }
}

# ---------------------------------------------------------------------------
# run it
# ---------------------------------------------------------------------------
Section 'run'
$p = Start-Process -FilePath $exePath -WorkingDirectory $win64 -PassThru -ErrorAction SilentlyContinue
if (-not $p) { $report.Add('FAILED to start process'); $report -join "`r`n"; return }

$report.Add("started PID $($p.Id)")
$seenModules = @{}
$peakWs = 0
$sawSwapChain = $false
$pollMs = 200
$elapsedMs = 0
$limitMs = $SampleSeconds * 1000

while ($elapsedMs -lt $limitMs) {
    $p.Refresh()
    if ($p.HasExited) { break }
    try {
        foreach ($m in $p.Modules) { $seenModules[$m.ModuleName] = $true }
        if ($p.WorkingSet64 -gt $peakWs) { $peakWs = $p.WorkingSet64 }
    } catch { }
    Start-Sleep -Milliseconds $pollMs
    $elapsedMs += $pollMs
}
$p.Refresh()
$exited = $p.HasExited
if ($exited) {
    $report.Add("EXITED after ~$([math]::Round($elapsedMs/1000,1))s, exit code $($p.ExitCode) (0x$('{0:X8}' -f $p.ExitCode))")
} else {
    $report.Add("still running after $SampleSeconds s (peak working set $([math]::Round($peakWs/1MB)) MB)")
    $report.Add('  -> a process that survives means the earlier silent exit was not universal')
}

Section 'graphics modules loaded'
$interesting = 'd3d11','d3d12','D3D12Core','dxgi','d3dcompiler','nvapi','igd','vulkan','D3D10','opengl32'
foreach ($k in $interesting) {
    $hit = $seenModules.Keys | Where-Object { $_ -match $k }
    $report.Add(('{0,-14} {1}' -f $k, $(if ($hit) { $hit -join ', ' } else { '-' })))
}
$report.Add("total modules observed: $($seenModules.Count)")

# ---------------------------------------------------------------------------
# post-run artifacts
# ---------------------------------------------------------------------------
Section 'post-run artifacts'
foreach ($w in $watch) {
    if (-not (Test-Path -LiteralPath $w)) { continue }
    if (Test-Path -LiteralPath $w -PathType Leaf) {
        $i = Get-Item -LiteralPath $w
        $report.Add(('{0,-70} {1}  {2} bytes' -f $w, $i.LastWriteTime, $i.Length))
    } else {
        Get-ChildItem -LiteralPath $w -Recurse -File -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -gt (Get-Date).AddMinutes(-5) } |
            ForEach-Object { $report.Add(('  NEW {0} ({1} bytes)' -f $_.FullName, $_.Length)) }
    }
}

$proxyLog = Join-Path $win64 'd3d11_proxy.log'
if (-not (Test-Path -LiteralPath $proxyLog)) { $proxyLog = Join-Path $env:LOCALAPPDATA 'd3d11_proxy.log' }
if (Test-Path -LiteralPath $proxyLog) {
    $lines = Get-Content -LiteralPath $proxyLog -ErrorAction SilentlyContinue
    Section "proxy log ($($lines.Count) lines)"
    $keys = 'ForceWARP|WARP adapter|D3D11CreateDevice ->|created:|FAILED|VERDICT|FIX:|SwapChain|Present'
    $hits = $lines | Select-String -Pattern $keys
    if ($hits) { $hits | Select-Object -First 30 | ForEach-Object { $report.Add('  ' + $_) } }
    else { $report.Add('  (no device-creation or failure lines)') }
    $report.Add('  --- last 6 lines ---')
    $lines | Select-Object -Last 6 | ForEach-Object { $report.Add('  ' + $_) }
}

$crashLogs = Join-Path $GameRoot 'Saved\Logs\com.happyelemets.sdk.logs'
if (Test-Path -LiteralPath $crashLogs) {
    Section 'SDK crash logs'
    $newest = Get-ChildItem -LiteralPath $crashLogs -File -ErrorAction SilentlyContinue |
              Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($newest) {
        $report.Add("newest: $($newest.Name) @ $($newest.LastWriteTime)")
        if ($newest.Extension -eq '.crash') {
            $report.Add('--- crash text ---')
            Get-Content -LiteralPath $newest.FullName | Select-Object -First 6 | ForEach-Object { $report.Add('  ' + $_) }
        }
    }
}

$ueLog = Join-Path $GameRoot 'Saved\Logs\SilverPalaceClient.log'
Section 'UE log'
if (Test-Path -LiteralPath $ueLog) {
    $report.Add("exists: $((Get-Item -LiteralPath $ueLog).Length) bytes")
    Get-Content -LiteralPath $ueLog -Tail 25 | ForEach-Object { $report.Add('  ' + $_) }
} else {
    $report.Add('ABSENT - the engine never initialised its log writer, so it dies before UE logging starts')
    $report.Add('(this is the single most informative fact: a rendering failure would still write a log)')
}

$report -join "`r`n"
