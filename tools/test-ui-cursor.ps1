# Interactive regression test for the search-field cursor.
#
# It launches a temporary copy in --preview mode, moves the real pointer over
# the search field, clear button, filter flyout and About card, and compares the
# cursor handle returned by GetCursorInfo with the system arrow / I-beam handles.
# The preview uses temporary data and Start-menu roots, and skips the sign-in
# task reconciliation, so it cannot alter the real task or shortcuts.
#
# Requires an interactive desktop. Run from a normal PowerShell session:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test-ui-cursor.ps1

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

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Threading;

public static class NouiCursorTestNative
{
    [StructLayout(LayoutKind.Sequential)]
    private struct POINT { public int X; public int Y; }

    [StructLayout(LayoutKind.Sequential)]
    private struct RECT { public int Left; public int Top; public int Right; public int Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct CURSORINFO
    {
        public int cbSize;
        public int flags;
        public IntPtr hCursor;
        public POINT ptScreenPos;
    }

    [UnmanagedFunctionPointer(CallingConvention.Winapi)]
    private delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lparam);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc callback, IntPtr lparam);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint processId);

    [DllImport("user32.dll")]
    private static extern bool IsWindowVisible(IntPtr hwnd);

    [DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr hwnd, int command);

    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hwnd);

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    private static extern bool SetWindowPos(IntPtr hwnd, IntPtr insertAfter, int x, int y, int cx, int cy, uint flags);

    [DllImport("user32.dll")]
    private static extern bool ClientToScreen(IntPtr hwnd, ref POINT point);

    [DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(IntPtr hwnd);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool GetCursorInfo(ref CURSORINFO info);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool GetCursorPos(out POINT point);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool SetCursorPos(int x, int y);

    [DllImport("user32.dll")]
    private static extern IntPtr LoadCursor(IntPtr instance, IntPtr name);

    [DllImport("user32.dll")]
    private static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extraInfo);

    [DllImport("user32.dll")]
    private static extern IntPtr SendMessage(IntPtr hwnd, uint message, IntPtr wparam, IntPtr lparam);

    [DllImport("user32.dll")]
    private static extern bool PostMessage(IntPtr hwnd, uint message, IntPtr wparam, IntPtr lparam);

    [DllImport("user32.dll")]
    private static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);

    private const uint WM_KEYDOWN = 0x0100;
    private const uint WM_KEYUP = 0x0101;
    private const uint WM_CHAR = 0x0102;
    private const uint WM_CLOSE = 0x0010;
    private const int VK_ESCAPE = 0x1B;
    private const uint LEFT_DOWN = 0x0002;
    private const uint LEFT_UP = 0x0004;

    public static void EnablePerMonitorDpi()
    {
        // DPI-awareness is best-effort: an older host may already have set it.
        try { SetThreadDpiAwarenessContext(new IntPtr(-4)); } catch { }
    }

    public static IntPtr FindVisibleWindow(int processId)
    {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr hwnd, IntPtr lparam)
        {
            uint owner = 0;
            GetWindowThreadProcessId(hwnd, out owner);
            if (owner == (uint)processId && IsWindowVisible(hwnd))
            {
                found = hwnd;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static void PrepareWindow(IntPtr hwnd, int captionX, int captionY)
    {
        // Keep the test window above other windows while the pointer is moved.
        ShowWindow(hwnd, 5);
        // Do not move it: crossing into another monitor's DPI would make the app
        // recover its layout position mid-test. NOMOVE keeps the coordinates stable.
        SetWindowPos(hwnd, new IntPtr(-1), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0040);
        SetForegroundWindow(hwnd);
        // A click on the caption makes activation deterministic even when the
        // foreground lock refuses SetForegroundWindow from this host.
        MoveCursor(captionX, captionY);
        Thread.Sleep(120);
        mouse_event(LEFT_DOWN, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(60);
        mouse_event(LEFT_UP, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(180);
    }

    public static bool IsForeground(IntPtr hwnd)
    {
        return GetForegroundWindow() == hwnd;
    }

    public static bool SaveCursorPosition(out int x, out int y)
    {
        POINT point;
        bool ok = GetCursorPos(out point);
        x = point.X;
        y = point.Y;
        return ok;
    }

    public static bool RestoreCursorPosition(int x, int y)
    {
        return SetCursorPos(x, y);
    }

    public static void MoveCursor(int x, int y)
    {
        SetCursorPos(x, y);
        // A one-pixel real move makes Windows re-send WM_SETCURSOR under the
        // pointer; it also clears a stale shell wait cursor left by launching
        // this test process. The two moves cancel each other.
        mouse_event(0x0001, 1, 0, 0, UIntPtr.Zero);
        mouse_event(0x0001, unchecked((uint)-1), 0, 0, UIntPtr.Zero);
    }

    public static void GetClientOrigin(IntPtr hwnd, out int x, out int y)
    {
        POINT point = new POINT();
        ClientToScreen(hwnd, ref point);
        x = point.X;
        y = point.Y;
    }

    public static double GetScale(IntPtr hwnd)
    {
        uint dpi = GetDpiForWindow(hwnd);
        return dpi == 0 ? 1.0 : dpi / 96.0;
    }

    public static string CursorState()
    {
        CURSORINFO info = new CURSORINFO();
        info.cbSize = Marshal.SizeOf(typeof(CURSORINFO));
        if (!GetCursorInfo(ref info)) return "error:" + Marshal.GetLastWin32Error();
        if ((info.flags & 1) == 0) return "hidden";
        IntPtr current = info.hCursor;
        IntPtr arrow = LoadCursor(IntPtr.Zero, new IntPtr(32512));
        IntPtr ibeam = LoadCursor(IntPtr.Zero, new IntPtr(32513));
        IntPtr appStarting = LoadCursor(IntPtr.Zero, new IntPtr(32650));
        if (current == arrow) return "arrow";
        if (current == ibeam) return "ibeam";
        if (current == appStarting) return "busy";
        return "other:0x" + current.ToInt64().ToString("X");
    }

    public static void ClickCursor()
    {
        mouse_event(LEFT_DOWN, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(60);
        mouse_event(LEFT_UP, 0, 0, 0, UIntPtr.Zero);
    }

    public static void TypeChar(IntPtr hwnd, char ch)
    {
        SendMessage(hwnd, WM_CHAR, new IntPtr(ch), new IntPtr(1));
    }

    public static void PressEscape(IntPtr hwnd)
    {
        SendMessage(hwnd, WM_KEYDOWN, new IntPtr(VK_ESCAPE), new IntPtr(0x00010001));
        SendMessage(hwnd, WM_KEYUP, new IntPtr(VK_ESCAPE), new IntPtr(0xC0010001));
    }

    public static void CloseWindow(IntPtr hwnd)
    {
        PostMessage(hwnd, WM_CLOSE, IntPtr.Zero, IntPtr.Zero);
    }
}
'@

[NouiCursorTestNative]::EnablePerMonitorDpi()

# Layout constants from src/ui.cpp at 96 DPI / DIP units. The window class
# starts at 1040 x 760 DIP and the search row is fixed at the left edge.
$searchTextX = 300.0
$searchClearX = 386.0
$searchY = 130.0
$filterX = 426.0
$captionX = 200.0
$captionBandY = 10.0

$tempBase = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\')
$root = Join-Path $tempBase ('noui_cursor_' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$dataDir = Join-Path $root 'data'
$menuDir = Join-Path $root 'menu'
$appExe = Join-Path $root 'app.exe'
$processes = [System.Collections.Generic.List[System.Diagnostics.Process]]::new()
$savedCursor = $null
$savedForeground = [IntPtr]::Zero
$script:failed = $false

function Start-Preview([string[]]$PreviewArgs) {
    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $appExe
    $psi.Arguments = '--preview ' + ($PreviewArgs -join ' ')
    $psi.UseShellExecute = $false
    $psi.WorkingDirectory = $root
    $psi.EnvironmentVariables['NOUI_DATA_DIR'] = $dataDir
    $psi.EnvironmentVariables['NOUI_SCAN_ROOT'] = $menuDir
    $psi.EnvironmentVariables['NOUI_NO_ELEVATE'] = '1'
    $psi.EnvironmentVariables['NOUI_LOG'] = '1'
    $psi.EnvironmentVariables['NOUI_TEST_IPC_SUFFIX'] = 'cursor' + $PID
    $psi.EnvironmentVariables['NOUI_TEST_SKIP_TASK_RECONCILE'] = '1'
    foreach ($name in @('NOUI_TEST_SESSION_STATE_FILE', 'NOUI_TEST_OTHER_PROFILES')) {
        [void]$psi.EnvironmentVariables.Remove($name)
    }
    $process = [System.Diagnostics.Process]::Start($psi)
    $processes.Add($process)
    return $process
}

function Wait-Window($process) {
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($process.HasExited) { throw "preview exited before showing a window (code $($process.ExitCode))" }
        $hwnd = [NouiCursorTestNative]::FindVisibleWindow($process.Id)
        if ($hwnd -ne [IntPtr]::Zero) { return $hwnd }
        Start-Sleep -Milliseconds 100
    }
    throw 'preview did not show a visible window within 30 seconds'
}

function Assert-Cursor([string]$step, [string]$expected) {
    $deadline = [DateTime]::UtcNow.AddSeconds(3)
    $actual = ''
    do {
        $actual = [NouiCursorTestNative]::CursorState()
        if ($actual -eq $expected) { break }
        Start-Sleep -Milliseconds 50
    } while ([DateTime]::UtcNow -lt $deadline)
    if ($actual -ne $expected) { throw "$step`: expected $expected, got $actual" }
    Write-Host "  PASS  $step ($expected)"
}

function Move-To([double]$x, [double]$y) {
    [NouiCursorTestNative]::MoveCursor($script:sx0 + [int][Math]::Round($x * $script:scale),
                                       $script:sy0 + [int][Math]::Round($y * $script:scale))
}

function Stop-Preview($process, [IntPtr]$hwnd) {
    if ($hwnd -ne [IntPtr]::Zero) { [NouiCursorTestNative]::CloseWindow($hwnd) }
    if ($process.HasExited) { return }
    if (-not $process.WaitForExit(4000)) {
        try { $process.Kill() } catch { }
        try { [void]$process.WaitForExit(2000) } catch { }
    }
}

try {
    New-Item -ItemType Directory -Force -Path $dataDir, $menuDir | Out-Null
    Copy-Item -LiteralPath $Exe -Destination $appExe
    [IO.File]::WriteAllText((Join-Path $menuDir 'QQ.url'),
        "[InternetShortcut]`r`nURL=https://example.com/`r`n", [Text.Encoding]::ASCII)

    $saveX = 0
    $saveY = 0
    if ([NouiCursorTestNative]::SaveCursorPosition([ref]$saveX, [ref]$saveY)) {
        $savedCursor = @($saveX, $saveY)
    }
    $savedForeground = [NouiCursorTestNative]::GetForegroundWindow()

    Write-Host 'Preview: query present, then cleared at a stationary pointer'
    $proc = Start-Preview @('--query', 'QQ')
    $hwnd = Wait-Window $proc
    try { [void]$proc.WaitForInputIdle(10000) } catch { }
    $script:scale = [NouiCursorTestNative]::GetScale($hwnd)
    $cx = 0
    $cy = 0
    [NouiCursorTestNative]::GetClientOrigin($hwnd, [ref]$cx, [ref]$cy)
    $script:sx0 = $cx
    $script:sy0 = $cy
    [NouiCursorTestNative]::PrepareWindow($hwnd,
        $cx + [int][Math]::Round($captionX * $script:scale),
        $cy + [int][Math]::Round($captionBandY * $script:scale))
    if (-not [NouiCursorTestNative]::IsForeground($hwnd)) {
        throw 'the preview window did not become foreground; this test needs an interactive desktop'
    }
    Start-Sleep -Milliseconds 250
    $script:scale = [NouiCursorTestNative]::GetScale($hwnd)
    [NouiCursorTestNative]::GetClientOrigin($hwnd, [ref]$cx, [ref]$cy)
    $script:sx0 = $cx
    $script:sy0 = $cy

    Move-To $searchTextX $searchY
    Assert-Cursor 'search text area, query present' 'ibeam'

    Move-To $searchClearX $searchY
    Assert-Cursor 'clear X hit area, query present' 'arrow'

    [NouiCursorTestNative]::ClickCursor()
    Assert-Cursor 'same clear-X spot after clicking it (X is gone)' 'ibeam'

    [NouiCursorTestNative]::TypeChar($hwnd, [char]'Q')
    Assert-Cursor 'same spot after a query makes the X reappear' 'arrow'

    Move-To $searchTextX $searchY
    Assert-Cursor 'search text area before opening the filter flyout' 'ibeam'

    Move-To $filterX $searchY
    Assert-Cursor 'filter button' 'arrow'
    [NouiCursorTestNative]::ClickCursor()
    Move-To $searchTextX $searchY
    Assert-Cursor 'search text area while the filter flyout is open' 'arrow'

    [NouiCursorTestNative]::PressEscape($hwnd)
    Assert-Cursor 'search text area after closing the filter flyout' 'ibeam'

    Stop-Preview $proc $hwnd
    $processes.Remove($proc) | Out-Null

    Write-Host 'Preview: About card open'
    $proc = Start-Preview @('--query', 'QQ', '--about')
    $hwnd = Wait-Window $proc
    try { [void]$proc.WaitForInputIdle(10000) } catch { }
    $script:scale = [NouiCursorTestNative]::GetScale($hwnd)
    [NouiCursorTestNative]::GetClientOrigin($hwnd, [ref]$cx, [ref]$cy)
    $script:sx0 = $cx
    $script:sy0 = $cy
    [NouiCursorTestNative]::PrepareWindow($hwnd,
        $cx + [int][Math]::Round($captionX * $script:scale),
        $cy + [int][Math]::Round($captionBandY * $script:scale))
    if (-not [NouiCursorTestNative]::IsForeground($hwnd)) {
        throw 'the About preview window did not become foreground'
    }
    Start-Sleep -Milliseconds 250
    $script:scale = [NouiCursorTestNative]::GetScale($hwnd)
    [NouiCursorTestNative]::GetClientOrigin($hwnd, [ref]$cx, [ref]$cy)
    $script:sx0 = $cx
    $script:sy0 = $cy

    Move-To $searchTextX $searchY
    Assert-Cursor 'search text area while About is open' 'arrow'

    [NouiCursorTestNative]::PressEscape($hwnd)
    Assert-Cursor 'search text area after closing About' 'ibeam'

    Stop-Preview $proc $hwnd
    $processes.Remove($proc) | Out-Null

    Write-Host 'RESULT: ok'
}
catch {
    $script:failed = $true
    Write-Host ('FAILED: ' + $_.Exception.Message) -ForegroundColor Red
    $log = Join-Path $dataDir 'log.txt'
    if (Test-Path -LiteralPath $log) {
        Write-Host '--- log (last 12 lines) ---'
        Get-Content -LiteralPath $log -Tail 12 | ForEach-Object { Write-Host $_ }
    }
}
finally {
    foreach ($process in @($processes)) {
        if (-not $process.HasExited) {
            try { $process.Kill() } catch { }
            try { [void]$process.WaitForExit(2000) } catch { }
        }
    }
    if ($savedCursor -ne $null) {
        [void][NouiCursorTestNative]::RestoreCursorPosition($savedCursor[0], $savedCursor[1])
    }
    if ($savedForeground -ne [IntPtr]::Zero) {
        [void][NouiCursorTestNative]::SetForegroundWindow($savedForeground)
    }
    if (-not $KeepTemp) {
        try { Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue } catch { }
    } else {
        Write-Host "Temp files kept at $root"
    }
}

if ($script:failed) { exit 1 }
exit 0
