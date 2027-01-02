# Dump the named exports of a PE file (DLL/EXE).
#
#   powershell -ExecutionPolicy Bypass -File .\tools\dump-exports.ps1 "C:\path\to\D3D12Core.dll"
#
# Prints "Name @Ordinal" per line, ordered by name. Useful to build a .def that matches a
# game's own copy of D3D12Core.dll / d3d11.dll before writing a proxy for it.

param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string]$Path
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $Path)) {
    Write-Error "file not found: $Path"
    exit 1
}

$b = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Path))

$pe = [BitConverter]::ToInt32($b, 0x3C)
$nsec = [BitConverter]::ToUInt16($b, $pe + 6)
$optsz = [BitConverter]::ToUInt16($b, $pe + 20)
$oh = $pe + 24
$magic = [BitConverter]::ToUInt16($b, $oh)
$dd = $oh + $(if ($magic -eq 0x20b) { 112 } else { 96 })
$expRva = [BitConverter]::ToUInt32($b, $dd)

if ($expRva -eq 0) {
    Write-Host "$Path has no export directory"
    exit 0
}

$secs = @()
$so = $oh + $optsz
for ($i = 0; $i -lt $nsec; $i++) {
    $o = $so + $i * 40
    $secs += , @(
        [BitConverter]::ToUInt32($b, $o + 12),  # VirtualAddress
        [BitConverter]::ToUInt32($b, $o + 8),   # VirtualSize
        [BitConverter]::ToUInt32($b, $o + 20)   # PointerToRawData
    )
}

function Convert-RvaToOffset([int]$rva) {
    foreach ($s in $secs) {
        if ($rva -ge $s[0] -and $rva -lt ($s[0] + $s[1])) { return $s[2] + ($rva - $s[0]) }
    }
    return -1
}

$e = Convert-RvaToOffset $expRva
if ($e -lt 0) { Write-Error "cannot map export directory"; exit 1 }

$nNames = [BitConverter]::ToUInt32($b, $e + 24)
$namesRva = [BitConverter]::ToUInt32($b, $e + 32)
$ordsRva = [BitConverter]::ToUInt32($b, $e + 36)
$baseOrd = [BitConverter]::ToUInt32($b, $e + 16)

$n2 = Convert-RvaToOffset $namesRva
$o2 = Convert-RvaToOffset $ordsRva

$rows = for ($i = 0; $i -lt $nNames; $i++) {
    $nr = [BitConverter]::ToUInt32($b, $n2 + $i * 4)
    $no = Convert-RvaToOffset $nr
    $end = $no
    while ($b[$end] -ne 0) { $end++ }
    $nm = [Text.Encoding]::ASCII.GetString($b, $no, $end - $no)
    $ord = [BitConverter]::ToUInt16($b, $o2 + $i * 2) + $baseOrd
    [pscustomobject]@{ Name = $nm; Ordinal = $ord }
}

Write-Host "=== $Path ==="
Write-Host "exported by name: $($rows.Count)  ordinal base: $baseOrd"
Write-Host ""
$rows | Sort-Object Ordinal | ForEach-Object { "{0,-46} @{1}" -f $_.Name, $_.Ordinal }
