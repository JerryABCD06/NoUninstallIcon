param(
    [string]$Exe = '',
    [switch]$KeepTemp
)

# Session-gating test for the background watcher.
#
# Runs watcher instances in temporary data/scan directories. The real instance
# and its session IPC objects are left alone: NOUI_TEST_IPC_SUFFIX gives the
# test's background mutex, session state/event and state-lock mutex unique names.
# Session activity is simulated with NOUI_TEST_SESSION_STATE_FILE, so the desktop
# is never locked. Both variables exist only for tests (see docs/testing.md).

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $Exe) { $Exe = Join-Path $repoRoot 'build\NoUninstallIcon.exe' }
if (-not (Test-Path -LiteralPath $Exe)) {
    Write-Host "FAIL: executable not found: $Exe (run build.bat first)"
    exit 1
}
$sourceExe = $Exe

$script:failures = 0
$base = Join-Path ([IO.Path]::GetTempPath()) ('noui_gate_' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $base | Out-Null
# Run a copy from the temp directory. An executable started straight from the
# build directory can hang before it writes anything on some machines/AV setups.
$Exe = Join-Path $base 'NoUninstallIcon.exe'
Copy-Item -LiteralPath $sourceExe -Destination $Exe -Force

function Check([bool]$Ok, [string]$What) {
    if ($Ok) { Write-Host "PASS: $What" }
    else { Write-Host "FAIL: $What"; $script:failures++ }
}

function Write-Utf8([string]$Path, [string]$Text) {
    $encoding = New-Object System.Text.UTF8Encoding($false)
    [IO.File]::WriteAllText($Path, $Text, $encoding)
}

function New-Shortcut([string]$Path) {
    $shell = New-Object -ComObject WScript.Shell
    $shortcut = $shell.CreateShortcut($Path)
    $shortcut.TargetPath = Join-Path $env:WINDIR 'System32\notepad.exe'
    $shortcut.Save()
}

function Is-Hidden([string]$Path) {
    return ((Get-Item -LiteralPath $Path -Force).Attributes -band [IO.FileAttributes]::Hidden) -ne 0
}

function Write-Settings([string]$DataDir) {
    Write-Utf8 (Join-Path $DataDir 'settings.json') ("{`r`n  `"version`": 1,`r`n  `"autostart`": `"silent`",`r`n  `"filter`": `"none`"`r`n}`r`n")
}

function Write-Records([string]$DataDir, [string[]]$Paths) {
    $records = @()
    foreach ($path in $Paths) {
        $records += [ordered]@{ path = $path; desiredHidden = $true; wasHidden = $false }
    }
    $document = [ordered]@{ version = 1; records = $records }
    Write-Utf8 (Join-Path $DataDir 'user-records.json') ($document | ConvertTo-Json -Depth 6)
}

function Wait-For([scriptblock]$Condition, [int]$TimeoutMs = 6000) {
    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMs)
    while ([DateTime]::UtcNow -lt $deadline) {
        if (& $Condition) { return $true }
        Start-Sleep -Milliseconds 100
    }
    return [bool](& $Condition)
}

function Set-TestEnvironment([string]$Dir, [string]$Suffix, [string]$StateFile) {
    $env:NOUI_DATA_DIR = Join-Path $Dir 'data'
    $env:NOUI_SCAN_ROOT = Join-Path $Dir 'menu'
    $env:NOUI_NO_ELEVATE = '1'
    $env:NOUI_LOG = '1'
    $env:NOUI_TEST_IPC_SUFFIX = $Suffix
    if ([string]::IsNullOrEmpty($StateFile)) {
        Remove-Item Env:NOUI_TEST_SESSION_STATE_FILE -ErrorAction SilentlyContinue
    } else {
        $env:NOUI_TEST_SESSION_STATE_FILE = $StateFile
    }
}

function Start-TestWatcher([string]$Dir, [string]$Suffix, [string]$StateFile) {
    Set-TestEnvironment $Dir $Suffix $StateFile
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $Exe
    $info.Arguments = '--background --no-tray --log'
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    return [System.Diagnostics.Process]::Start($info)
}

function Stop-TestWatcher([string]$Dir, [string]$Suffix, [string]$StateFile) {
    Set-TestEnvironment $Dir $Suffix $StateFile
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $Exe
    $info.Arguments = '--stop-watcher --log'
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $process = [System.Diagnostics.Process]::Start($info)
    if (-not $process.WaitForExit(15000)) {
        try { $process.Kill() } catch {}
        return -1
    }
    return $process.ExitCode
}

function Read-Log([string]$DataDir) {
    $path = Join-Path $DataDir 'log.txt'
    if (-not (Test-Path -LiteralPath $path)) { return '' }
    return [IO.File]::ReadAllText($path)
}

function Count-Lines([string]$Text, [string]$Needle) {
    return ([regex]::Matches($Text, [regex]::Escape($Needle))).Count
}

Write-Host "Executable: $sourceExe (copied to $Exe)"
Write-Host "Temp root:  $base"

try {
    # ------------------------------------------------------------------
    # A. Simulated inactive session: initial apply, file events, unlock.
    # ------------------------------------------------------------------
    Write-Host ''
    Write-Host 'A. simulated locked / switched-away session'
    $dirA = Join-Path $base 'locked'
    $menuA = Join-Path $dirA 'menu'
    $dataA = Join-Path $dirA 'data'
    New-Item -ItemType Directory -Force -Path $menuA, $dataA | Out-Null
    $firstA = Join-Path $menuA 'Gate One.lnk'
    $secondA = Join-Path $menuA 'Gate Two.lnk'
    New-Shortcut $firstA
    Write-Settings $dataA
    Write-Records $dataA @($firstA)
    $stateA = Join-Path $dirA 'session-state.txt'
    Write-Utf8 $stateA '0'

    $watcherA = Start-TestWatcher $dirA 'gateA' $stateA
    Start-Sleep -Milliseconds 2600
    Check (-not $watcherA.HasExited) 'A1: watcher stays alive while the session is inactive'
    Check (-not (Is-Hidden $firstA)) 'A2: the first apply is skipped while inactive'

    Write-Utf8 $stateA '1'
    $ok = Wait-For { Is-Hidden $firstA } 6000
    Check $ok 'A3: becoming active applies the pending record'

    Write-Utf8 $stateA '0'
    Start-Sleep -Milliseconds 2600
    [IO.File]::SetAttributes($firstA, [IO.FileAttributes]::Archive)
    Start-Sleep -Milliseconds 2500
    Check (-not (Is-Hidden $firstA)) 'A4: a file event while inactive does not hide the shortcut again'

    New-Shortcut $secondA
    Write-Records $dataA @($firstA, $secondA)
    Start-Sleep -Milliseconds 1500
    Check (-not (Is-Hidden $secondA)) 'A5: a record added while inactive is not applied yet'

    Write-Utf8 $stateA '1'
    $ok = Wait-For { (Is-Hidden $firstA) -and (Is-Hidden $secondA) } 6000
    Check $ok 'A6: becoming active reloads records and catches up both shortcuts'

    Write-Utf8 $stateA '0'
    Start-Sleep -Milliseconds 2600
    $stopCodeA = Stop-TestWatcher $dirA 'gateA' $stateA
    Check ($stopCodeA -eq 0) 'A7: --stop-watcher succeeds while the session is inactive'
    $exitedA = $watcherA.WaitForExit(6000)
    Check $exitedA 'A8: the watcher exits on a stop request while inactive'
    if (-not $exitedA) { try { $watcherA.Kill() } catch {} }

    $logA = Read-Log $dataA
    Check ((Count-Lines $logA 'watcher: session active=0') -ge 2) 'A9: log records the session becoming inactive'
    Check ($logA.Contains('watcher: session not active, skipping the first apply')) 'A10: log records the skipped first apply'
    Check ((Count-Lines $logA 'watcher: caught up after becoming active (1 changed)') -eq 1) 'A11: first catch-up applied one shortcut'
    Check ((Count-Lines $logA 'watcher: caught up after becoming active (2 changed)') -eq 1) 'A12: second catch-up applied both shortcuts'
    Check ((Count-Lines $logA 'watcher: caught up after becoming active') -eq 2) 'A13: exactly one catch-up per activation'
    Check ($logA.Contains('watcher: mode=-2')) 'A14: the stop request was handled while inactive'

    # ------------------------------------------------------------------
    # B. Real WTS query path in the current, unlocked session.
    # ------------------------------------------------------------------
    Write-Host ''
    Write-Host 'B. real WTS query (unlocked active session)'
    $dirB = Join-Path $base 'realwts'
    $menuB = Join-Path $dirB 'menu'
    $dataB = Join-Path $dirB 'data'
    New-Item -ItemType Directory -Force -Path $menuB, $dataB | Out-Null
    $firstB = Join-Path $menuB 'WTS Gate.lnk'
    New-Shortcut $firstB
    Write-Settings $dataB
    Write-Records $dataB @($firstB)

    $watcherB = Start-TestWatcher $dirB 'gateB' ''
    $ok = Wait-For { Is-Hidden $firstB } 6000
    Check $ok 'B1: the real WTS path sees the active unlocked session and applies'
    $stopCodeB = Stop-TestWatcher $dirB 'gateB' ''
    Check ($stopCodeB -eq 0) 'B2: --stop-watcher succeeds for the real-WTS watcher'
    $exitedB = $watcherB.WaitForExit(6000)
    Check $exitedB 'B3: the real-WTS watcher exits'
    if (-not $exitedB) { try { $watcherB.Kill() } catch {} }
    $logB = Read-Log $dataB
    Check ((Count-Lines $logB 'watcher: session active=1') -ge 1) 'B4: log records the session as active'
    Check (-not $logB.Contains('skipping the first apply')) 'B5: no skipped first apply in the active session'

    # ------------------------------------------------------------------
    # C. A malformed state fixture must fall back to the real WTS query,
    #    not silently disable the watcher.
    # ------------------------------------------------------------------
    Write-Host ''
    Write-Host 'C. malformed session-state fixture falls back to WTS'
    $dirC = Join-Path $base 'fallback'
    $menuC = Join-Path $dirC 'menu'
    $dataC = Join-Path $dirC 'data'
    New-Item -ItemType Directory -Force -Path $menuC, $dataC | Out-Null
    $firstC = Join-Path $menuC 'Fallback Gate.lnk'
    New-Shortcut $firstC
    Write-Settings $dataC
    Write-Records $dataC @($firstC)
    $stateC = Join-Path $dirC 'session-state.txt'
    Write-Utf8 $stateC 'x'

    $watcherC = Start-TestWatcher $dirC 'gateC' $stateC
    $ok = Wait-For { Is-Hidden $firstC } 6000
    Check $ok 'C1: a malformed fixture falls back to WTS and still watches'
    $stopCodeC = Stop-TestWatcher $dirC 'gateC' $stateC
    Check ($stopCodeC -eq 0) 'C2: --stop-watcher succeeds for the fallback watcher'
    $exitedC = $watcherC.WaitForExit(6000)
    Check $exitedC 'C3: the fallback watcher exits'
    if (-not $exitedC) { try { $watcherC.Kill() } catch {} }
    $logC = Read-Log $dataC
    Check ((Count-Lines $logC 'watcher: session active=1') -ge 1) 'C4: fallback log reports the active session'
}
finally {
    foreach ($watcher in @($watcherA, $watcherB, $watcherC)) {
        if ($null -ne $watcher) {
            try {
                if (-not $watcher.HasExited) { $watcher.Kill() }
            } catch {}
        }
    }
}

Write-Host ''
if ($script:failures -eq 0) {
    Write-Host 'RESULT: ok (session gating scenarios passed)'
    if (-not $KeepTemp) {
        Remove-Item $base -Recurse -Force -ErrorAction SilentlyContinue
    } else {
        Write-Host "Temp kept: $base"
    }
    exit 0
}

Write-Host "RESULT: $($script:failures) check(s) failed; temp kept: $base"
foreach ($dir in @('locked', 'realwts', 'fallback')) {
    $logPath = Join-Path (Join-Path $base $dir) 'data\log.txt'
    if (Test-Path -LiteralPath $logPath) {
        Write-Host ''
        Write-Host "--- $dir log ---"
        Get-Content -LiteralPath $logPath | Select-Object -Last 60
    }
}
exit 1
