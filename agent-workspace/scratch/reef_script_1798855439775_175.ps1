$g="C:\Program Files\SilverPalaceLauncherGlobal\Silver Palace\SilverPalace\Binaries\Win64"
$targets = Get-ChildItem $g -Filter *.dll | Where-Object { $_.Length -lt 60000000 } | Select-Object -ExpandProperty FullName
$targets += "$g\SilverPalaceClient-Win64-Shipping.exe"
$needles = @{ "Unknown error" = [Text.Encoding]::ASCII.GetBytes("Unknown error"); "Unknown_error_u16" = [Text.Encoding]::Unicode.GetBytes("Unknown error") }
foreach($t in $targets){
  if(-not (Test-Path -LiteralPath $t)){ continue }
  $b=[IO.File]::ReadAllBytes($t)
  foreach($k in $needles.Keys){
    $n=$needles[$k]; $hits=@()
    for($i=0;$i -le $b.Length-$n.Length;$i++){ 
      $m=$true
      for($j=0;$j -lt $n.Length;$j++){ if($b[$i+$j] -ne $n[$j]){ $m=$false; break } }
      if($m){ $hits+=$i; if($hits.Count -ge 4){break} }
    }
    if($hits.Count){ "{0,-40} {1,-18} hits at {2}" -f (Split-Path $t -Leaf), $k, ($hits -join ',') }
  }
}