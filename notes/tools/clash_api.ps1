param([string]$Method = 'GET', [string]$Path = '/version', [string]$Body = '', [switch]$NoAuth)
$ErrorActionPreference = 'Stop'
$cfgDir = Join-Path $env:APPDATA 'io.github.clash-verge-rev.clash-verge-rev'
$secret = ''
foreach ($line in Get-Content (Join-Path $cfgDir 'config.yaml')) {
  if ($line -match '^secret:\s*(.+)$') { $secret = $Matches[1].Trim().Trim('"').Trim("'") }
}
$pipeName = [System.IO.Directory]::GetFiles('\\.\pipe\') | Where-Object { $_ -like '*verge-mihomo-production*' } | Select-Object -First 1
if (-not $pipeName) { Write-Error 'no mihomo pipe'; exit 1 }
$name = $pipeName.Substring($pipeName.LastIndexOf('\') + 1)
$pipe = New-Object System.IO.Pipes.NamedPipeClientStream('.', $name, [System.IO.Pipes.PipeDirection]::InOut)
$pipe.Connect(3000)
$w = New-Object System.IO.StreamWriter($pipe)
$w.NewLine = "`r`n"
$w.AutoFlush = $true
if ($NoAuth) { $req = "$Method $Path HTTP/1.1`r`nHost: localhost`r`nConnection: close`r`n" } else { $req = "$Method $Path HTTP/1.1`r`nHost: localhost`r`nAuthorization: Bearer $secret`r`nConnection: close`r`n" }
if ($Body) {
  $req += "Content-Type: application/json`r`nContent-Length: $([Text.Encoding]::UTF8.GetByteCount($Body))`r`n`r`n$Body"
} else {
  $req += "`r`n"
}
$w.Write($req)
$r = New-Object System.IO.StreamReader($pipe)
$out = $r.ReadToEnd()
$pipe.Close()
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$out
