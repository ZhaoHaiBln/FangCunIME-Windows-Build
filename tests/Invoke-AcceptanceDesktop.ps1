# Keep the installed GUI, Win32 clipboard and TSF host in the same logon session.
[CmdletBinding()]
param([Parameter(Mandatory)] [ValidateSet('upgrade','pairing')] [string] $Stage, [string] $ChildEnv)
$ErrorActionPreference = 'Stop'
if ($ChildEnv) {
    $job = Get-Content -Raw -LiteralPath $ChildEnv | ConvertFrom-Json -AsHashtable
    foreach ($pair in $job.env.GetEnumerator()) {
        [Environment]::SetEnvironmentVariable($pair.Key, $pair.Value, 'Process')
    }
}
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or !$IsWindows) {
    throw 'Requires a disposable GitHub-hosted Windows runner'
}
$repo = (Resolve-Path "$PSScriptRoot/..").Path
Set-Location $repo
function Invoke-Stage {
    if ($Stage -eq 'pairing') {
        & python "$PSScriptRoot/pairing_installed_windows.py" --exe "$env:RUNNER_TEMP/FangCunUpgradeTest/FangCunIME/FangCunSettings.exe" --report "$env:RUNNER_TEMP/pairing-result.json"
    } else {
        & "$PSHOME/pwsh.exe" -NoProfile -File "$PSScriptRoot/Test-FinalUpgrade.ps1" -OldSetup "$env:RUNNER_TEMP/fangcun-final-0.6.15/FangCunIME-0.6.15-win64-setup.exe" -NewSetup "$repo/out/FangCunIME-0.6.16-win64-setup.exe"
    }
}
if ($ChildEnv) {
    try {
        "Interactive task session=$([Diagnostics.Process]::GetCurrentProcess().SessionId), interactive=$([Environment]::UserInteractive)" > $job.log
        Invoke-Stage *>> $job.log
        $code = $LASTEXITCODE
    } catch {
        $_.Exception.Message >> $job.log
        $code = 1
    }
    Set-Content -LiteralPath $job.done -Value ([int]$code)
    exit $code
}
$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$session = [Diagnostics.Process]::GetCurrentProcess().SessionId
$desktops = @(Get-CimInstance Win32_Process -Filter "Name = 'explorer.exe'" | Where-Object {
    (Invoke-CimMethod -InputObject $_ -MethodName GetOwnerSid -ErrorAction SilentlyContinue).Sid -eq $sid
} | Select-Object -ExpandProperty SessionId -Unique)
Write-Host "Host session=$session, interactive=$([Environment]::UserInteractive), same-user Explorer sessions=[$($desktops -join ',')]."
if ($session -gt 0 -and [Environment]::UserInteractive -and (!$desktops.Count -or $session -in $desktops)) {
    Invoke-Stage
    exit $LASTEXITCODE
}
$taskName = "FangCunGuiTest-$([Guid]::NewGuid().ToString('N'))"
$dir = (New-Item -ItemType Directory -Path "$env:RUNNER_TEMP/$taskName").FullName
$config = Join-Path $dir 'config.json'
$done = Join-Path $dir 'exit.txt'
$log = Join-Path $dir 'console.log'
$envCopy = @{}
foreach ($name in @('PATH','INCLUDE','LIB','LIBPATH','RUNNER_TEMP','RUNNER_ENVIRONMENT','GITHUB_ACTIONS','RUNNER_OS','VCToolsInstallDir','WindowsSdkDir','WindowsSDKVersion','SystemDrive','PYTHONIOENCODING')) {
    $value = [Environment]::GetEnvironmentVariable($name, 'Process')
    if ($null -ne $value) { $envCopy[$name] = $value }
}
@{env=$envCopy; log=$log; done=$done} | ConvertTo-Json | Set-Content -LiteralPath $config
try {
    $action = New-ScheduledTaskAction -Execute "$PSHOME/pwsh.exe" -Argument "-NoProfile -File `"$PSCommandPath`" -Stage $Stage -ChildEnv `"$config`"" -WorkingDirectory $repo
    $principal = New-ScheduledTaskPrincipal -UserId $sid -LogonType Interactive -RunLevel Highest
    $registered = Register-ScheduledTask -TaskName $taskName -Action $action -Principal $principal
    Start-ScheduledTask -InputObject $registered
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    while (!(Test-Path $log) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 400 }
    if (!(Test-Path $log)) {
        Stop-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue
        Write-Warning 'No same-user interactive token started the scheduled child; running the test in the CI session.'
        Invoke-Stage
        exit $LASTEXITCODE
    }
    $deadline = [DateTime]::UtcNow.AddMinutes(9)
    while (!(Test-Path $done) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Get-Content -LiteralPath $log | Out-Host
    if (!(Test-Path $done)) { throw 'Interactive test exceeded its deadline' }
    exit ([int](Get-Content -Raw -LiteralPath $done))
} finally {
    Stop-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $dir -Recurse -Force -ErrorAction SilentlyContinue
}
