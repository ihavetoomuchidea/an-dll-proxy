cd c:/Users/SnyX/Downloads/dllproxy
git add -A README.md docs
git -c user.name="SnyX" -c user.email="snyx@users.noreply.github.com" commit -q -m "Docs: d3d11 proxy usage, UAV repair semantics, WARP limits"
git push origin main 2>&1 | Out-String
Start-Sleep -Seconds 30
$h = @{ 'User-Agent'='ps' }
$sha = (git rev-parse --short HEAD)
for ($k=0; $k -lt 20; $k++) {
  $r = Invoke-RestMethod -Uri "https://api.github.com/repos/ihavetoomuchidea/an-dll-proxy/actions/runs?per_page=3" -Headers $h
  $run = $r.workflow_runs | Where-Object { $_.head_sha.StartsWith($sha) } | Select-Object -First 1
  if ($run) { break }
  Start-Sleep -Seconds 15
}
for ($i=0; $i -lt 45; $i++) {
  if ($run.status -eq 'completed') { break }
  Start-Sleep -Seconds 15
  $run = Invoke-RestMethod -Uri "https://api.github.com/repos/ihavetoomuchidea/an-dll-proxy/actions/runs/$($run.id)" -Headers $h
}
"final: $($run.status)/$($run.conclusion) run=$($run.id)"
$a = Invoke-RestMethod -Uri "https://api.github.com/repos/ihavetoomuchidea/an-dll-proxy/actions/runs/$($run.id)/artifacts" -Headers $h
$a.artifacts | Select-Object name,size_in_bytes | Format-Table -AutoSize