[CmdletBinding()]
param([Parameter(Mandatory)] [string] $OldSetup, [Parameter(Mandatory)] [string] $NewSetup)

$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_OS -ne 'Windows' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted') {
    throw 'This installation test requires an ephemeral GitHub-hosted Windows runner'
}
# Native probe uses 77 to report unavailable desktop APIs. Handle each exit explicitly.
$PSNativeCommandUseErrorActionPreference = $false
$OldSetup = (Resolve-Path -LiteralPath $OldSetup).Path
$NewSetup = (Resolve-Path -LiteralPath $NewSetup).Path
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$testRoot = Join-Path $env:RUNNER_TEMP 'FangCunUpgradeTest'
$installed = Join-Path $testRoot 'FangCunIME'
$profilePath = Join-Path $env:LOCALAPPDATA 'FangCunIME'
$settingsExe = Join-Path $installed 'FangCunSettings.exe'
if ((Get-FileHash $OldSetup).Hash -ne 'aae79398038d14d58f7dfb98e257844ba830745f0849d6014609ff2bfbd34c2a') {
    throw 'The old installer differs from the c39d7b7 final release'
}
$installerHash = (Get-FileHash $NewSetup).Hash
Write-Host "UPGRADE_TEST_SETUP_SHA256=$installerHash"
New-Item -ItemType Directory -Path $testRoot | Out-Null

function Install-Setup([string] $file, [string] $version) {
    $log = Join-Path $testRoot "inno-$version.log"
    $process = Start-Process -FilePath $file -ArgumentList @('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/SP-',"/DIR=`"$installed`"","/LOG=`"$log`"") -PassThru -Wait
    if ($process.ExitCode -ne 0) {
        Get-Content $log -Tail 20
        throw "Inno Setup $version returned $($process.ExitCode)"
    }
    $current = (Get-Item $settingsExe).VersionInfo.ProductVersion
    if ($current -ne $version) { throw "Expected installed $version, found $current" }
    # Identical uninstaller registration and COM server location prove the same installation was updated.
    $uninstall = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{A7F6E5D4-3C2B-4A19-8F0E-1D2C3B4A5968}_is1'
    if ($uninstall.DisplayVersion -ne $version -or $uninstall.InstallLocation.TrimEnd('\') -ne $installed) {
        throw "Uninstaller registration did not identify the installation of $version"
    }
    $clsid = Get-Item 'Registry::HKEY_CLASSES_ROOT\CLSID\{A7F6E5D4-3C2B-4A19-8F0E-1D2C3B4A5968}\InprocServer32'
    if ($clsid.GetValue('') -ne (Join-Path $installed 'FangCunTSF.dll')) { throw 'Unexpected TSF registration' }
    Write-Host "PASS installed $version and verified registered TSF and same uninstall identity"
}

function Test-Readback([int] $port) {
    $savedArgs = $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS
    $process = $null
    try {
        $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = "--remote-debugging-address=127.0.0.1 --remote-debugging-port=$port"
        $process = Start-Process $settingsExe -PassThru
        node "$PSScriptRoot/upgrade_readback.mjs" $port | Out-Host
        return $LASTEXITCODE
    } finally {
        if ($null -ne $process -and -not $process.HasExited) {
            Stop-Process -Id $process.Id -Force
            $process.WaitForExit(10000) | Out-Null
        }
        $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = $savedArgs
    }
}

function Test-Typing([string] $phase) {
    try {
        return & "$PSScriptRoot/Invoke-InstalledTyping.ps1" -InstallDir $installed -Phase $phase
    } catch {
        Write-Warning "INSTALLED_TYPING[$phase]=FAILED $($_.Exception.Message)"
        return 1
    }
}

function Get-ProfileHashes {
    $hashes = @{}
    $files = @((Get-Item "$profilePath/settings.ini"), (Get-Item "$profilePath/clipboard.json"), (Get-Item "$profilePath/user.db"))
    $files += @(Get-ChildItem "$profilePath/skins" -File -Recurse)
    foreach ($file in $files) { $hashes[$file.FullName] = (Get-FileHash $file.FullName).Hash }
    return $hashes
}

Install-Setup $OldSetup '0.6.14'
python "$PSScriptRoot/upgrade_fixture.py" $profilePath $installed "$repo/installer/skins/checksums.json"
if ($LASTEXITCODE -ne 0) { throw 'Old profile fixture could not be initialized' }
$oldRead = Test-Readback 18317
if ($oldRead -notin 0,77) { throw 'Old final failed to load the synthetic old-version profile' }
$oldTyping = Test-Typing 'before'
$oldExeHash = (Get-FileHash $settingsExe).Hash
$oldHashes = Get-ProfileHashes
$payload = @('assets/dict.db','assets/pinyin-v1.dbz','assets/pinyin-v1.json')
$payload += @(Get-ChildItem "$installed/Skins" -Filter '*.fcskin' | ForEach-Object { 'Skins/' + $_.Name })
if ($payload.Count -ne 6) { throw 'Old final did not install exactly three original skin files' }
$oldPayload = @{}
foreach ($name in $payload) { $oldPayload[$name] = (Get-FileHash "$installed/$name").Hash }

Install-Setup $NewSetup '0.6.15'
foreach ($name in $payload) {
    if ((Get-FileHash "$installed/$name").Hash -ne $oldPayload[$name]) { throw "Installed payload changed: $name" }
}
if ((Get-FileHash $settingsExe).Hash -eq $oldExeHash) { throw 'Settings executable was not replaced during upgrade' }
$newHashes = Get-ProfileHashes
if ($newHashes.Count -ne $oldHashes.Count) { throw 'Installed profile files changed across the upgrade' }
foreach ($name in $oldHashes.Keys) {
    if ($newHashes[$name] -ne $oldHashes[$name]) { throw "Changed user data after upgrade: $name" }
}
Write-Host "PASS no-uninstall 0.6.14 -> 0.6.15, unchanged user settings / selected skin / skin payloads / pinned history / user database / bundled dictionaries"
$newRead = Test-Readback 18318
if ($newRead -notin 0,77 -or ($oldRead -eq 0 -and $newRead -ne 0)) { throw 'New client failed native profile readback' }
$newTyping = Test-Typing 'after'
if ((Get-FileHash $NewSetup).Hash -ne $installerHash) { throw 'Tested setup file changed during validation' }
Write-Host "UPGRADE_READBACK_OLD=$oldRead NEW=$newRead (0=passed,77=unavailable)"
Write-Host "UPGRADE_TYPING_OLD=$oldTyping NEW=$newTyping (0=Han commit with candidate window,1=observed failure,77=unavailable)"
if ($newTyping -eq 1 -or ($oldTyping -eq 0 -and $newTyping -ne 0)) {
    Set-Content (Join-Path $testRoot 'typing-failed') "Old $oldTyping New $newTyping"
    Write-Warning 'Installed-package typing failed; flag saved for the final gate after clipboard tests'
}
exit 0
