# install-to-game.ps1 - install the d3d11 / d3d12 proxies into a UE5 game folder.
#
# Self-elevating: the game lives under Program Files, so writing there needs admin.
# Run it normally (double-click / right-click "Run with PowerShell"); it re-launches itself
# with a UAC prompt.
#
#   powershell -ExecutionPolicy Bypass -File .\install-to-game.ps1
#   powershell -ExecutionPolicy Bypass -File .\install-to-game.ps1 -SourceDir "C:\path\to\artifact"
#
# What it does by default:
#   1. copies d3d11.dll + d3d11_proxy.ini into <Game>\Binaries\Win64
#   2. sets the UAV repairs on and LogLevel=2 so the first run is fully logged
#   3. writes <Game>\Saved\Config\Windows\Engine.ini forcing the DX11 RHI
#      (the D3D12/SM6 path cannot run on hardware that tops out at feature level 11_1)
#
# Optional -WithD3D12 also installs the D3D12Core.dll proxy (backs up the original first).
#
# Revert everything with uninstall-from-game.ps1.

[CmdletBinding()]
param(
    [string]$GameRoot = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace',
    [string]$SourceDir = '',
    [switch]$WithD3D12,
    [bool]$ForceDX11RHI = $true
)

$ErrorActionPreference = 'Stop'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $pr = New-Object Security.Principal.WindowsPrincipal($id)
    return $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Test-Writable {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { return $false }
    $probe = Join-Path $Path ('.write-probe-{0}' -f [guid]::NewGuid().ToString('N').Substring(0, 8))
    try {
        [IO.File]::WriteAllText($probe, 'x')
        Remove-Item -LiteralPath $probe -Force
        return $true
    } catch {
        return $false
    }
}

# ---------------------------------------------------------------------------
# self-elevate, preserving the original arguments
# ---------------------------------------------------------------------------
$win64Probe = Join-Path $GameRoot 'Binaries\Win64'
if (-not (Test-Admin) -and -not (Test-Writable $win64Probe)) {
    Write-Host 'Requesting administrator rights (UAC prompt)...'
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"{0}"' -f $PSCommandPath),
                 '-GameRoot', ('"{0}"' -f $GameRoot), '-ForceDX11RHI', ('$' + $ForceDX11RHI.ToString().ToLower()))
    if ($SourceDir) { $argList += @('-SourceDir', ('"{0}"' -f $SourceDir)) }
    if ($WithD3D12) { $argList += '-WithD3D12' }
    Start-Process -FilePath 'powershell.exe' -ArgumentList $argList -Verb RunAs
    return
}

Write-Host '=== d3d12/d3d11 proxy installer ===' -ForegroundColor Cyan
Write-Host "GameRoot : $GameRoot"
Write-Host "Elevated : $([bool](Test-Admin))"

# ---------------------------------------------------------------------------
# locate the built binaries
# ---------------------------------------------------------------------------
function Find-SourceDir {
    param([string]$Hint)
    $candidates = @()
    if ($Hint) { $candidates += $Hint }
    $candidates += @(
        (Join-Path $PSScriptRoot '..\dist'),
        (Join-Path $PSScriptRoot '..'),
        (Join-Path $env:TEMP 'sp-install-src'),
        (Join-Path $env:USERPROFILE 'Downloads\d3d12-proxy-x64')
    )
    foreach ($c in $candidates) {
        if (-not $c) { continue }
        if (-not (Test-Path -LiteralPath $c)) { continue }
        if (Test-Path -LiteralPath (Join-Path $c 'd3d11.dll')) { return (Resolve-Path -LiteralPath $c).Path }
    }
    return $null
}

$src = Find-SourceDir $SourceDir
if (-not $src) {
    Write-Error "Could not find d3d11.dll. Pass -SourceDir pointing at the extracted artifact."
    exit 1
}
Write-Host "Source   : $src"

# ---------------------------------------------------------------------------
# sanity check the game layout
# ---------------------------------------------------------------------------
$win64 = Join-Path $GameRoot 'Binaries\Win64'
if (-not (Test-Path -LiteralPath $win64)) {
    Write-Error "Not a UE5 game folder, missing: $win64"
    exit 1
}
$exe = Get-ChildItem -LiteralPath $win64 -Filter '*-Win64-Shipping.exe' -File -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $exe) { Write-Warning "No *-Win64-Shipping.exe found in $win64" } else { Write-Host "Exe      : $($exe.Name)" }

# ---------------------------------------------------------------------------
# 1. d3d11 proxy
# ---------------------------------------------------------------------------
$dstD3d11 = Join-Path $win64 'd3d11.dll'
$srcD3d11 = Join-Path $src 'd3d11.dll'
$originalD3d11 = Join-Path $win64 'd3d11.dll.original'

# Save the pristine file exactly once, under a fixed name. Using a timestamped backup and
# picking the newest one on uninstall is unreliable: Copy-Item preserves the source
# LastWriteTime, so the proxy copy can look older than the original it replaced.
if (Test-Path -LiteralPath $dstD3d11) {
    $isOurs = $false
    try {
        $isOurs = (Get-FileHash -LiteralPath $dstD3d11 -Algorithm SHA256).Hash -eq
                  (Get-FileHash -LiteralPath $srcD3d11 -Algorithm SHA256).Hash
    } catch { $isOurs = $false }

    if ($isOurs) {
        Write-Host 'Existing d3d11.dll is already this proxy; keeping the saved original.'
    } elseif (-not (Test-Path -LiteralPath $originalD3d11)) {
        Copy-Item -LiteralPath $dstD3d11 -Destination $originalD3d11 -Force
        Write-Host "Saved original d3d11.dll ($((Get-Item -LiteralPath $originalD3d11).Length) bytes) -> d3d11.dll.original"
    } else {
        Write-Host 'd3d11.dll.original already exists; not overwriting it.'
    }
}
Copy-Item -LiteralPath $srcD3d11 -Destination $dstD3d11 -Force
Write-Host "Installed d3d11.dll ($((Get-Item -LiteralPath $dstD3d11).Length) bytes)" -ForegroundColor Green

# ---------------------------------------------------------------------------
# 2. ini, with logging and the UAV repairs switched on
# ---------------------------------------------------------------------------
$dstIni = Join-Path $win64 'd3d11_proxy.ini'
if (Test-Path -LiteralPath $src) {
    if (Test-Path -LiteralPath (Join-Path $src 'd3d11_proxy.ini')) {
        Copy-Item -LiteralPath (Join-Path $src 'd3d11_proxy.ini') -Destination $dstIni -Force
    }
}
$iniText = @'
[d3d12_proxy]
; Diagnostic run: verbose logging, all repairs enabled.
LogLevel=2
ClampFeatureLevel=1
MaxFeatureLevel=11_1
D3D11InjectUavOnStructuredBuffers=1
D3D11FixRawViewStride=1
D3D11InjectUavOnTextures=0
D3D11TranslateBgraUav=1
LogFormatSupport=1
ForceWARP=0
'@
Set-Content -LiteralPath $dstIni -Value $iniText -Encoding ASCII
Write-Host 'Wrote d3d11_proxy.ini (LogLevel=2, UAV repairs on)' -ForegroundColor Green

# ---------------------------------------------------------------------------
# 3. optional D3D12Core proxy
# ---------------------------------------------------------------------------
if ($WithD3D12) {
    $d3d12Dir = Join-Path $win64 'D3D12'
    if (Test-Path -LiteralPath $d3d12Dir) {
        $core = Join-Path $d3d12Dir 'D3D12Core.dll'
        $real = Join-Path $d3d12Dir 'D3D12Core_real.dll'
        if ((Test-Path -LiteralPath $core) -and -not (Test-Path -LiteralPath $real)) {
            Copy-Item -LiteralPath $core -Destination $real -Force
            Write-Host 'Backed up original D3D12Core.dll -> D3D12Core_real.dll'
        }
        if (Test-Path -LiteralPath (Join-Path $src 'D3D12Core.dll')) {
            Copy-Item -LiteralPath (Join-Path $src 'D3D12Core.dll') -Destination $core -Force
            Copy-Item -LiteralPath (Join-Path $src 'd3d12_proxy.ini') -Destination (Join-Path $d3d12Dir 'd3d12_proxy.ini') -Force -ErrorAction SilentlyContinue
            Write-Host 'Installed D3D12Core.dll proxy' -ForegroundColor Green
        } else {
            Write-Warning 'D3D12Core.dll not found in source dir; skipped'
        }
    } else {
        Write-Warning "No D3D12 folder under $win64; skipped D3D12 proxy"
    }
}

# ---------------------------------------------------------------------------
# 4. force the DX11 RHI
# ---------------------------------------------------------------------------
if ($ForceDX11RHI) {
    $cfgDir = Join-Path $GameRoot 'Saved\Config\Windows'
    New-Item -ItemType Directory -Force -Path $cfgDir | Out-Null
    $engineIni = Join-Path $cfgDir 'Engine.ini'

    $marker = '; --- proxy installer settings ---'
    if (Test-Path -LiteralPath $engineIni) {
        $existing = Get-Content -LiteralPath $engineIni -Raw
        if ($existing -match [regex]::Escape($marker)) {
            # Our own block from a previous run: strip it so re-running does not duplicate.
            $existing = ($existing -split [regex]::Escape($marker))[0].TrimEnd()
            Set-Content -LiteralPath $engineIni -Value $existing -Encoding UTF8
        } else {
            # A genuine user/engine file: keep one backup before touching it.
            Copy-Item -LiteralPath $engineIni -Destination (Join-Path $cfgDir "Engine.ini.bak-$stamp") -Force
        }
    }

    $block = @'

; --- proxy installer settings ---
; Feature level 11_1 hardware cannot run the D3D12/SM6 path, so use the DX11 RHI, which
; needs only SM5. The d3d11.dll proxy repairs the UAV creation that fails in D3D11RHI.
[/Script/WindowsTargetPlatform.WindowsTargetSettings]
DefaultGraphicsRHI=DefaultGraphicsRHI_DX11

[SystemSettings]
; Render fewer pixels: software/weak paths are fill-rate bound.
r.ScreenPercentage=50
r.Shadow.Virtual.Enable=0
r.ShadowQuality=1
r.DynamicGlobalIlluminationMethod=0
r.ReflectionMethod=0
r.DefaultFeature.AntiAliasing=0
r.PostProcessAAQuality=0
r.DefaultFeature.MotionBlur=0
r.DefaultFeature.Bloom=0
r.VolumetricFog=0
r.SSR.Quality=0
r.MaxAnisotropy=1
r.Streaming.PoolSize=512
r.VSync=0
t.MaxFPS=30
'@
    Add-Content -LiteralPath $engineIni -Value $block -Encoding UTF8
    Write-Host "Wrote $engineIni (DX11 RHI forced)" -ForegroundColor Green
}

# ---------------------------------------------------------------------------
# summary
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '=== installed ===' -ForegroundColor Cyan
Write-Host "  $dstD3d11"
Write-Host "  $dstIni"
if ($ForceDX11RHI) { Write-Host "  $(Join-Path $GameRoot 'Saved\Config\Windows\Engine.ini')" }
Write-Host ''
Write-Host 'Start the game THROUGH THE LAUNCHER, then look for the log at:' -ForegroundColor Yellow
Write-Host "  $win64\d3d11_proxy.log"
Write-Host "  $env:LOCALAPPDATA\d3d11_proxy.log   (fallback when the game folder is read-only)"
Write-Host ''
Write-Host 'Revert with: .\uninstall-from-game.ps1' -ForegroundColor Yellow
