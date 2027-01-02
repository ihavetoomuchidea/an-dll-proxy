# uninstall-from-game.ps1 - revert everything install-to-game.ps1 changed.
#
# Self-elevating, same as the installer.
#
#   powershell -ExecutionPolicy Bypass -File .\uninstall-from-game.ps1

[CmdletBinding()]
param(
    [string]$GameRoot = 'C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace'
)

$ErrorActionPreference = 'Stop'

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

if (-not (Test-Admin) -and -not (Test-Writable (Join-Path $GameRoot 'Binaries\Win64'))) {
    Write-Host 'Requesting administrator rights (UAC prompt)...'
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"{0}"' -f $PSCommandPath),
                 '-GameRoot', ('"{0}"' -f $GameRoot))
    Start-Process -FilePath 'powershell.exe' -ArgumentList $argList -Verb RunAs
    return
}

Write-Host '=== d3d12/d3d11 proxy uninstaller ===' -ForegroundColor Cyan
$win64 = Join-Path $GameRoot 'Binaries\Win64'
if (-not (Test-Path -LiteralPath $win64)) { Write-Error "missing: $win64"; exit 1 }

# --- d3d11 proxy ---
$d3d11 = Join-Path $win64 'd3d11.dll'
if (Test-Path -LiteralPath $d3d11) {
    Remove-Item -LiteralPath $d3d11 -Force
    Write-Host 'Removed d3d11.dll' -ForegroundColor Green
}

# Restore the saved original (fixed name written by the installer).
$originalD3d11 = Join-Path $win64 'd3d11.dll.original'
if (Test-Path -LiteralPath $originalD3d11) {
    Copy-Item -LiteralPath $originalD3d11 -Destination $d3d11 -Force
    Remove-Item -LiteralPath $originalD3d11 -Force
    Write-Host 'Restored original d3d11.dll from d3d11.dll.original' -ForegroundColor Green
} else {
    # Older installs used timestamped backups; pick the earliest name, which is the first
    # file that was replaced and therefore the pristine one.
    $bak = Get-ChildItem -LiteralPath $win64 -Filter 'd3d11.dll.bak-*' -File -ErrorAction SilentlyContinue |
           Sort-Object Name | Select-Object -First 1
    if ($bak) {
        Copy-Item -LiteralPath $bak.FullName -Destination $d3d11 -Force
        Write-Host "Restored d3d11.dll from $($bak.Name) (legacy timestamped backup)" -ForegroundColor Green
    }
}

foreach ($f in @('d3d11_proxy.ini', 'd3d11_proxy.log', 'd3d12_proxy.log')) {
    $p = Join-Path $win64 $f
    if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force; Write-Host "Removed $f" }
}
$fallbackLog = Join-Path $env:LOCALAPPDATA 'd3d11_proxy.log'
if (Test-Path -LiteralPath $fallbackLog) { Remove-Item -LiteralPath $fallbackLog -Force; Write-Host 'Removed LOCALAPPDATA\d3d11_proxy.log' }

# --- D3D12Core proxy ---
$d3d12Dir = Join-Path $win64 'D3D12'
$core = Join-Path $d3d12Dir 'D3D12Core.dll'
$real = Join-Path $d3d12Dir 'D3D12Core_real.dll'
if (Test-Path -LiteralPath $real) {
    Copy-Item -LiteralPath $real -Destination $core -Force
    Remove-Item -LiteralPath $real -Force
    Write-Host 'Restored original D3D12Core.dll' -ForegroundColor Green
}
foreach ($f in @('d3d12_proxy.ini', 'd3d12_proxy.log')) {
    $p = Join-Path $d3d12Dir $f
    if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force; Write-Host "Removed D3D12\$f" }
}

# --- engine config written by the installer ---
$cfgDir = Join-Path $GameRoot 'Saved\Config\Windows'
$engineIni = Join-Path $cfgDir 'Engine.ini'
if (Test-Path -LiteralPath $engineIni) {
    $existing = Get-Content -LiteralPath $engineIni -Raw
    $marker = '; --- proxy installer settings ---'
    if ($existing -match [regex]::Escape($marker)) {
        $cleaned = ($existing -split [regex]::Escape($marker))[0].TrimEnd()
        if ($cleaned.Length -eq 0) {
            Remove-Item -LiteralPath $engineIni -Force
            Write-Host 'Removed Engine.ini (it only contained installer settings)' -ForegroundColor Green
        } else {
            Set-Content -LiteralPath $engineIni -Value $cleaned -Encoding UTF8
            Write-Host 'Removed installer block from Engine.ini' -ForegroundColor Green
        }
    } else {
        Write-Host 'Engine.ini has no installer block; left untouched'
    }
}

Write-Host ''
Write-Host 'Reverted. Ask the launcher to verify files if anything still looks off.' -ForegroundColor Cyan
