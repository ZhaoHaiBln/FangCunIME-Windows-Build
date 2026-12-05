# Diagnostics for a failed installed-GUI probe. Never print URLs, credential data or full command lines.
[CmdletBinding()]
param([int] $SettingsPid, [int] $Port, [string] $Profile)
$ErrorActionPreference = 'Continue'
$line = Get-CimInstance Win32_Process -Filter "ProcessId = $SettingsPid"
if ($line) {
    $gui = Get-Process -Id $SettingsPid -ErrorAction SilentlyContinue
    $title = $gui.MainWindowTitle
    $kind = if (!$title) {'none'} elseif ($title -match 'WebView|runtime') {'WebView runtime dialog'} elseif ($title -match '方寸|FangCun') {'FangCun window'} else {'other window'}
    Write-Host "App PID=$SettingsPid session=$($line.SessionId), main window=$kind, responsive=$($gui.Responding)."
}
$edge = @(Get-CimInstance Win32_Process -Filter "Name='msedgewebview2.exe'" | Where-Object {
    $_.ParentProcessId -eq $SettingsPid -or ($_.CommandLine -and $_.CommandLine.Contains($Profile))
})
foreach ($child in $edge | Select-Object -First 16) {
    $type = [regex]::Match([string]$child.CommandLine,'--type=([^"\s]+)').Groups[1].Value
    $debugPort = [regex]::Match([string]$child.CommandLine,'--remote-debugging-port=(\d+)').Groups[1].Value
    Write-Host "Edge WebView PID=$($child.ProcessId), parent=$($child.ParentProcessId), session=$($child.SessionId), type=$type, debugging port=$debugPort."
}
$tcp = @(Get-NetTCPConnection -State Listen -LocalPort $Port -ErrorAction SilentlyContinue)
Write-Host "Matching WebView processes=$($edge.Count); CDP listeners=$($tcp.Count); user-data directory exists=$(Test-Path -LiteralPath $Profile)."
if (Test-Path $Profile) {
    $devtools = @(Get-ChildItem $Profile -Filter DevToolsActivePort -Recurse -Depth 2 -ErrorAction SilentlyContinue)
    Write-Host "DevToolsActivePort files=$($devtools.Count)."
}
