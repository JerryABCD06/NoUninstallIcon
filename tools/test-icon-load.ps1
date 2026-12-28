# Regression test for the icon worker pool and --capture teardown.
#
# It creates six temporary shortcuts, opens a real window through --capture
# (which shows it for 1.2 s and takes a screenshot), and checks:
# - the process exits with code 0 (WM_DESTROY stops the workers; no joinable
#   icon threads survive into object destruction);
# - exactly one serialized shell-provider warm-up ran;
# - no icon failed and was retried or given up;
# - the fixture and its screenshot exist.
#
# Everything lives under %TEMP%; NOUI_TEST_SKIP_TASK_RECONCILE keeps the real
# sign-in task out of the test. Requires an interactive desktop.

[CmdletBinding()]
param(
    [string]$Exe = '',
    [switch]$KeepTemp
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if (-not $Exe) {
    $Exe = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\NoUninstallIcon.exe'
}

if (-not (Test-Path -LiteralPath $Exe -PathType Leaf)) {
    Write-Host "No build found at $Exe; run build.bat first."
    exit 1
}

$root = Join-Path $env:TEMP ('noui_icons_' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$dataDir = Join-Path $root 'data'
$menuDir = Join-Path $root 'menu'
$appExe = Join-Path $root 'app.exe'
$capture = Join-Path $root 'capture.png'
$process = $null
$script:failed = $false

try {
    New-Item -ItemType Directory -Force -Path $dataDir, $menuDir | Out-Null
    Copy-Item -LiteralPath $Exe -Destination $appExe

    $targets = @(@(
        'C:\Windows\System32\notepad.exe',
        'C:\Windows\System32\cmd.exe',
        'C:\Windows\explorer.exe',
        'C:\Windows\System32\mspaint.exe',
        'C:\Windows\System32\winver.exe',
        'C:\Windows\System32\charmap.exe'
    ) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf })
    if (@($targets).Count -lt 3) {
        $targets = @('C:\Windows\System32\notepad.exe') * 6
    }
    while (@($targets).Count -lt 6) {
        $targets += $targets[$targets.Count % $targets.Count]
    }

    $shell = New-Object -ComObject WScript.Shell
    for ($i = 0; $i -lt 6; ++$i) {
        $shortcut = $shell.CreateShortcut((Join-Path $menuDir ("Icon Test {0}.lnk" -f ($i + 1))))
        $shortcut.TargetPath = $targets[$i]
        $shortcut.Save()
    }

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $appExe
    $psi.Arguments = '--capture "' + $capture + '"'
    $psi.UseShellExecute = $false
    $psi.WorkingDirectory = $root
    $psi.EnvironmentVariables['NOUI_DATA_DIR'] = $dataDir
    $psi.EnvironmentVariables['NOUI_SCAN_ROOT'] = $menuDir
    $psi.EnvironmentVariables['NOUI_NO_ELEVATE'] = '1'
    $psi.EnvironmentVariables['NOUI_LOG'] = '1'
    $psi.EnvironmentVariables['NOUI_TEST_IPC_SUFFIX'] = 'icontest' + $PID
    $psi.EnvironmentVariables['NOUI_TEST_SKIP_TASK_RECONCILE'] = '1'
    foreach ($name in @('NOUI_TEST_SESSION_STATE_FILE', 'NOUI_TEST_OTHER_PROFILES')) {
        [void]$psi.EnvironmentVariables.Remove($name)
    }

    $process = [System.Diagnostics.Process]::Start($psi)
    if (-not $process.WaitForExit(30000)) {
        try { $process.Kill() } catch { }
        throw 'the capture process did not exit within 30 seconds'
    }
    if ($process.ExitCode -ne 0) {
        throw "capture exited with $($process.ExitCode)"
    }
    if (-not (Test-Path -LiteralPath $capture -PathType Leaf) -or (Get-Item -LiteralPath $capture).Length -le 0) {
        throw 'the capture produced no non-empty PNG'
    }

    $logPath = Join-Path $dataDir 'log.txt'
    if (-not (Test-Path -LiteralPath $logPath -PathType Leaf)) {
        throw 'the run wrote no log'
    }
    $lines = @(Get-Content -LiteralPath $logPath)
    $scanned = @($lines | Where-Object { $_ -match 'Scan finished: 6 shortcuts' }).Count
    $warm = @($lines | Where-Object { $_ -match 'icon: shell provider warm-up ok' }).Count
    $failed = @($lines | Where-Object { $_ -match 'icon: failed to load' }).Count
    if ($scanned -ne 1) { throw "expected six scanned shortcuts, found $scanned scan-complete lines" }
    if ($warm -ne 1) { throw "expected one shell warm-up, found $warm" }
    if ($failed -ne 0) { throw "expected no icon failures, found $failed" }
    if (Test-Path -LiteralPath (Join-Path $dataDir 'crash.txt')) {
        throw 'the run wrote a crash report'
    }

    Write-Host '  PASS  capture exited cleanly'
    Write-Host '  PASS  six shortcuts scanned and a PNG written'
    Write-Host "  PASS  one shell-provider warm-up, no icon failures"
    Write-Host 'RESULT: ok'
}
catch {
    $script:failed = $true
    Write-Host ('FAILED: ' + $_.Exception.Message) -ForegroundColor Red
    $logPath = Join-Path $dataDir 'log.txt'
    if (Test-Path -LiteralPath $logPath) {
        Write-Host '--- log (last 20 lines) ---'
        Get-Content -LiteralPath $logPath -Tail 20 | ForEach-Object { Write-Host $_ }
    }
}
finally {
    if ($process -and -not $process.HasExited) {
        try { $process.Kill() } catch { }
        try { [void]$process.WaitForExit(2000) } catch { }
    }
    if (-not $KeepTemp) {
        try { Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue } catch { }
    } else {
        Write-Host "Temp files kept at $root"
    }
}

if ($script:failed) { exit 1 }
exit 0
