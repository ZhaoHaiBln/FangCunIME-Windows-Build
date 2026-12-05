# Run in the x64 MSVC developer shell after installation/upgrade on an isolated Windows runner.
param(
    [Parameter(Mandatory=$true)][string]$InstallDir,
    [string]$Phase = 'upgraded'
)
$ErrorActionPreference = 'Stop'
if (!(Test-Path -LiteralPath (Join-Path $InstallDir 'FangCunTSF.dll'))) { throw 'Installed TSF DLL is missing' }
$work = Join-Path $env:RUNNER_TEMP ('fangcun-typing-' + $Phase)
New-Item -ItemType Directory -Path $work -Force | Out-Null
Push-Location $work
try {
    $source = Join-Path $PSScriptRoot 'installed_typing.cpp'
    & cl.exe /nologo /EHsc /std:c++17 /utf-8 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 $source /Fe:typing-probe.exe /link ole32.lib user32.lib uuid.lib gdi32.lib | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'Could not compile the Windows TSF probe' }
    $bitmap = Join-Path $work 'candidate.bmp'
    $psi = [Diagnostics.ProcessStartInfo]::new((Join-Path $work 'typing-probe.exe'))
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.ArgumentList.Add($InstallDir)
    $psi.ArgumentList.Add($bitmap)
    $probe = [Diagnostics.Process]::Start($psi)
    $output = $probe.StandardOutput.ReadToEndAsync()
    if (!$probe.WaitForExit(45000)) {
        $probe.Kill($true)
        $probe.WaitForExit()
        Write-Warning "INSTALLED_TYPING[$Phase]=UNVERIFIED probe timeout in runner desktop"
        return 77
    }
    $report = $output.GetAwaiter().GetResult()
    Write-Host $report
    if ($probe.ExitCode -eq 77 -and $report.Contains('TYPING_RESULT=UNVERIFIED')) {
        Write-Warning "INSTALLED_TYPING[$Phase]=UNVERIFIED Windows runner prerequisites (see reason above)"
        return 77
    }
    if ($probe.ExitCode -ne 0 -or !$report.Contains('TYPING_RESULT=PASS')) { throw "Installed typing probe failed, exit $($probe.ExitCode)" }
    Write-Host "INSTALLED_TYPING[$Phase]=PASS"
    if ((Test-Path -LiteralPath $bitmap) -and $report.Contains('CANDIDATE_BITMAP=captured')) {
        Add-Type -AssemblyName System.Drawing
        $image = [Drawing.Bitmap]::new($bitmap)
        try {
            $png = Join-Path $work 'candidate.png'
            $image.Save($png, [Drawing.Imaging.ImageFormat]::Png)
            # Only release fixture pixels drawn by this process's candidate HWND. A screenshot
            # can be unavailable on headless hosts even when keystrokes and commit work.
            $bytes = [IO.File]::ReadAllBytes($png)
            if ($bytes.Length -le 49152) { Write-Host "CANDIDATE_PNG_$Phase=$([Convert]::ToBase64String($bytes))" }
        } finally { $image.Dispose() }
    }
    return 0
} finally { Pop-Location }
