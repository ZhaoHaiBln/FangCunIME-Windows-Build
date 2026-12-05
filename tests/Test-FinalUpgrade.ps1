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
if ((Get-FileHash $OldSetup).Hash -ne '029bc296737e202a40bd5f1e93edf9547c8e5049ea5fec4fead5087ca08490d7') {
    throw 'The old installer differs from the published 0.6.15 release'
}
$installerHash = (Get-FileHash $NewSetup).Hash
Write-Host "UPGRADE_TEST_SETUP_SHA256=$installerHash"
New-Item -ItemType Directory -Path $testRoot | Out-Null

function Install-Setup([string] $file, [string] $version) {
    $log = Join-Path $testRoot "inno-$version.log"
    Write-Host "Installing $version at $installed"
    # Do not let Restart Manager stop the CI job host if registration makes Windows load the TIP there.
    $process = Start-Process -FilePath $file -ArgumentList @('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/NOCLOSEAPPLICATIONS','/SP-',"/DIR=`"$installed`"","/LOG=`"$log`"") -PassThru
    if (-not $process.WaitForExit(180000)) {
        if (Test-Path $log) { Get-Content $log -Tail 30 | Out-Host }
        throw "Inno Setup $version did not complete in three minutes"
    }
    if ($process.ExitCode -ne 0) {
        if (Test-Path $log) { Get-Content $log -Tail 30 | Out-Host }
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

function Stop-TestCompanions {
    # TSF activation can start a tray instance which owns the WebView user-data directory.
    foreach ($companion in @(Get-Process -Name FangCunSettings -ErrorAction SilentlyContinue)) {
        if ($companion.Path -eq $settingsExe -and -not $companion.HasExited) {
            Stop-Process -Id $companion.Id -Force
            $companion.WaitForExit(10000) | Out-Null
        }
    }
}

function Test-Readback([int] $port) {
    $savedArgs = $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS
    $savedFolder = $env:WEBVIEW2_USER_DATA_FOLDER
    try {
        Stop-TestCompanions
        $env:WEBVIEW2_USER_DATA_FOLDER = Join-Path $testRoot "webview-$port"
        $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = "--remote-debugging-address=127.0.0.1 --remote-debugging-port=$port --disable-gpu --force-renderer-accessibility"
        $stderr = Join-Path $testRoot "webview-$port-stderr.txt"
        $process = Start-Process $settingsExe -WorkingDirectory $installed -RedirectStandardError $stderr -PassThru
        python "$PSScriptRoot/upgrade_readback_uia.py" $process.Id | Out-Host
        $result = $LASTEXITCODE
        if ($result -eq 77 -and !$process.HasExited) {
            node "$PSScriptRoot/upgrade_readback.mjs" $port | Out-Host
            $result = $LASTEXITCODE
        }
        if ($result -ne 0) {
            $process.Refresh()
            Write-Host "Settings diagnostics: process exited=$($process.HasExited) exitCode=$($process.ExitCode)"
            & "$PSScriptRoot/Get-AcceptanceWebView.ps1" -SettingsPid $process.Id -Port $port -Profile $env:WEBVIEW2_USER_DATA_FOLDER
            Get-CimInstance Win32_Process -Filter "ParentProcessId=$($process.Id)" |
                Select-Object Name, ProcessId | Format-Table | Out-Host
            if (Test-Path $stderr) { Get-Content $stderr -Tail 15 | Out-Host }
        }
        return $result
    } catch {
        Write-Warning "Installed settings readback failed: $($_.Exception.Message)"
        return 1
    } finally {
        Stop-TestCompanions
        $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = $savedArgs
        $env:WEBVIEW2_USER_DATA_FOLDER = $savedFolder
    }
}

function Test-Typing([string] $phase) {
    try {
        return & "$PSScriptRoot/Invoke-InstalledTyping.ps1" -InstallDir $installed -Phase $phase
    } catch {
        Write-Warning "INSTALLED_TYPING[$phase]=FAILED $($_.Exception.Message)"
        return 1
    } finally {
        Stop-TestCompanions
    }
}

function Get-SharedFileHash([string] $path) {
    # Dictionary assets and skins can be open in a host which loaded the registered IME.
    $sharing = [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
    $stream = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, $sharing)
    try { return [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($stream)) }
    finally { $stream.Dispose() }
}

function Get-ProfileHashes {
    $hashes = @{}
    $files = @((Get-Item "$profilePath/settings.ini"), (Get-Item "$profilePath/clipboard.json"))
    $files += @(Get-ChildItem "$profilePath/skins" -File -Recurse)
    foreach ($file in $files) { $hashes[$file.FullName] = Get-SharedFileHash $file.FullName }
    $hashes['logical-user-dictionary'] = python "$PSScriptRoot/upgrade_fixture.py" --user-dictionary-digest "$profilePath/user.db"
    if ($LASTEXITCODE -ne 0) { throw 'Could not read the persisted personal dictionary and learned frequencies' }
    return $hashes
}

Install-Setup $OldSetup '0.6.15'
python "$PSScriptRoot/upgrade_fixture.py" $profilePath $installed "$repo/installer/skins/checksums.json"
if ($LASTEXITCODE -ne 0) { throw 'Old profile fixture could not be initialized' }
# Do not launch a settings/TSF host before replacing the old installation.
# Windows can keep an activated TIP DLL loaded in the test session's shared processes.
$oldExeHash = (Get-FileHash $settingsExe).Hash
$oldHashes = Get-ProfileHashes
$payload = @('assets/dict.db','assets/pinyin-v1.dbz','assets/pinyin-v1.json')
$payload += @(Get-ChildItem "$installed/Skins" -Filter '*.fcskin' | ForEach-Object { 'Skins/' + $_.Name })
if ($payload.Count -ne 6) { throw 'Old final did not install exactly three original skin files' }
$oldPayload = @{}
foreach ($name in $payload) { $oldPayload[$name] = Get-SharedFileHash "$installed/$name" }
Write-Host "Recorded old-version profile, learned words, bundled dictionaries and three installed skin hashes before upgrade"

Install-Setup $NewSetup '0.6.16'
if ((Get-FileHash $settingsExe).Hash -eq $oldExeHash) { throw 'Settings executable was not replaced during upgrade' }
try {
    foreach ($name in $payload) {
        if ((Get-SharedFileHash "$installed/$name") -ne $oldPayload[$name]) { throw "Installed payload changed: $name" }
    }
    $newHashes = Get-ProfileHashes
    if ($newHashes.Count -ne $oldHashes.Count) { throw 'Installed profile files changed across the upgrade' }
    foreach ($name in $oldHashes.Keys) {
        if ($newHashes[$name] -ne $oldHashes[$name]) { throw "Changed user data after upgrade: $name" }
    }
    Write-Host "PASS no-uninstall 0.6.15 -> 0.6.16, unchanged user settings / selected skin / skin payloads / pinned history / user dictionary rows / bundled dictionaries"
} catch {
    Add-Content (Join-Path $testRoot 'readback-failed') $_.Exception.Message
    Write-Warning "Upgrade data preservation failed: $($_.Exception.Message); continuing independent tests"
}
$newRead = Test-Readback 18318
if ($newRead -notin 0,77) {
    Add-Content (Join-Path $testRoot 'readback-failed') "New client readback code $newRead"
    Write-Warning 'Installed-client readback failed; flag saved for the final gate after clipboard tests'
}
$newTyping = Test-Typing 'after'
# A separate foreground editor receives hardware-style SendInput only. Keep
# its receipt distinct from the explicit TSF host and component tests above.
& "$env:SystemRoot/System32/WindowsPowerShell/v1.0/powershell.exe" -NoProfile -ExecutionPolicy Bypass -STA -File "$PSScriptRoot/Invoke-DesktopTyping.ps1" -InstallDir $installed
$desktopTyping = $LASTEXITCODE
Write-Host "UPGRADE_FOREGROUND_TYPING=$desktopTyping (0=OS input in stock WPF editor,1=failure,77=unavailable)"
if ($desktopTyping -notin 0,77) {
    Add-Content (Join-Path $testRoot 'typing-failed') "Foreground editor typing code $desktopTyping"
}
if ((Get-FileHash $NewSetup).Hash -ne $installerHash) { throw 'Tested setup file changed during validation' }
Write-Host "UPGRADE_READBACK_NEW=$newRead (0=passed,77=unavailable)"
Write-Host "UPGRADE_TYPING_NEW=$newTyping (0=Han commit with candidate window,1=observed failure,77=unavailable)"
if ($newTyping -notin 0,77) {
    Set-Content (Join-Path $testRoot 'typing-failed') "New client typing code $newTyping"
    Write-Warning 'Installed-package typing failed; flag saved for the final gate after clipboard tests'
}
exit 0
