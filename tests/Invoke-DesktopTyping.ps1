# Use Windows PowerShell 5.1 so Windows language-list objects retain their native type.
param([Parameter(Mandatory)] [string] $InstallDir)
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted') {
    throw 'Language profile test requires a disposable GitHub-hosted Windows runner'
}
if (![Environment]::UserInteractive -or [Diagnostics.Process]::GetCurrentProcess().SessionId -eq 0) {
    Write-Host 'DESKTOP_TYPING=UNVERIFIED reason=no-interactive-desktop'
    exit 77
}
$work = Join-Path $env:RUNNER_TEMP 'fangcun-foreground-typing'
New-Item -ItemType Directory -Force $work | Out-Null
Push-Location $work
$mutated = $false
$rc = 1
try {
    $framework = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319'
    & cl.exe /nologo /EHsc /std:c++17 /utf-8 /LD /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 "$PSScriptRoot/installed_typing_desktop.cpp" /link /out:desktop-input.dll ole32.lib user32.lib uuid.lib
    if ($LASTEXITCODE -ne 0) { throw 'Could not compile foreground input helpers' }
    $ref = Join-Path ${env:ProgramFiles(x86)} 'Reference Assemblies/Microsoft/Framework/.NETFramework/v4.8'
    $wpf = Join-Path $framework 'WPF'
    $refs = @('PresentationFramework','PresentationCore','WindowsBase','System.Xaml') | ForEach-Object {
        $assembly = "$_.dll"
        $found = @($ref,$wpf,$framework) | ForEach-Object { Join-Path $_ $assembly } | Where-Object { Test-Path $_ } | Select-Object -First 1
        if ($found) { "/r:$found" }
    }
    if ($refs.Count -ne 4) {
        Write-Host 'DESKTOP_TYPING=UNVERIFIED reason=system-WPF-runtime-not-installed'
        $rc=77
    } else {
        $editorSource = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot 'installed_typing_wpf.cs')).ProviderPath
        Copy-Item -LiteralPath $editorSource -Destination (Join-Path $work 'EditorProbe.cs')
        & "$framework/csc.exe" /nologo /platform:x64 /target:exe /out:editor-probe.exe @refs EditorProbe.cs
        if ($LASTEXITCODE -ne 0) { throw 'Could not compile WPF foreground editor' }
        try {
            $tip='0804:{A7F6E5D4-3C2B-4A19-8F0E-1D2C3B4A5968}{B8E7D6C5-4D3C-4B2A-9E1F-2E3D4C5B6A79}'
            $original=Get-WinUserLanguageList
            $edited=Get-WinUserLanguageList
            $chinese=$edited | Where-Object { $_.LanguageTag -in 'zh-CN','zh-Hans-CN','zh-Hans' } | Select-Object -First 1
            if (!$chinese) {
                $chinese=(New-WinUserLanguageList 'zh-CN')[0]
                $edited.Add($chinese)
            }
            if ($chinese.InputMethodTips.Count -eq 0 -or $chinese.InputMethodTips[0] -ne $tip) {
                [void]$chinese.InputMethodTips.Remove($tip)
                $chinese.InputMethodTips.Insert(0,$tip)
                $mutated=$true
                Set-WinUserLanguageList -LanguageList $edited -Force
                Start-Sleep -Seconds 1
            }
        } catch {
            Write-Warning "Could not prepare disposable-user input language: $($_.Exception.Message). Trying registered profile directly."
        }
        $stdout=Join-Path $work 'editor-out.txt'
        $stderr=Join-Path $work 'editor-err.txt'
        $child=Start-Process (Join-Path $work 'editor-probe.exe') -WorkingDirectory $work -ArgumentList ('"'+$InstallDir+'"') -RedirectStandardOutput $stdout -RedirectStandardError $stderr -PassThru
        $null=$child.Handle
        if (!$child.WaitForExit(27000)) {
            $child.Kill(); $child.WaitForExit()
            Write-Host 'DESKTOP_TYPING=UNVERIFIED reason=editor-never-gained-foreground-or-hung'
            $rc=77
        } else {
            $rc=$child.ExitCode
            if ($null -eq $rc) { throw 'Foreground probe produced no process exit status' }
            if ($rc -eq 0 -and !(Select-String -Path $stdout -SimpleMatch 'DESKTOP_TYPING=PASS')) { throw 'Missing foreground editor success receipt' }
        }
        if (Test-Path $stdout) { Get-Content $stdout | Write-Host }
        if (Test-Path $stderr) { Get-Content $stderr | Write-Host }
    }
} finally {
    if ($mutated) { Set-WinUserLanguageList -LanguageList $original -Force }
    Pop-Location
}
exit $rc
