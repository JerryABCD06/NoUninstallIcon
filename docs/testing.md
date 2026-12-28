# Testing

What can be tested without touching a real Start menu, and what cannot be tested at all
from a headless session.

## Environment variables

| Variable | Effect |
|---|---|
| `NOUI_DATA_DIR` | use this directory instead of `%LOCALAPPDATA%\NoUninstallIcon` |
| `NOUI_SCAN_ROOT` | scan this directory instead of the real Start menu trees |
| `NOUI_NO_ELEVATE=1` | do not relaunch elevated |
| `NOUI_LOG=1` | write `log.txt` (any value except `0`) |
| `NOUI_KEYLOG=1` | log every key press, to find a key that never arrives |
| `NOUI_TEST_OTHER_PROFILES` | semicolon-separated data directories standing in for other accounts' `AppData``Local``NoUninstallIcon`; with it, `--cleanup` in `NOUI_DATA_DIR`/portable mode also restores and deletes those (fake-profile tests) |
| `NOUI_TEST_SESSION_STATE_FILE` | path to a file whose first character is `0` (locked / switched away: the session is inactive) or `1` (active); it replaces the WTS queries and is re-read on every check, for the session-gating tests. A missing or malformed file falls back to the real WTS queries |
| `NOUI_TEST_IPC_SUFFIX` | suffix for the session-scoped IPC names (background mutex, mode state/event, state-lock mutex), so a test watcher can run beside a real instance; test values are letters, digits, `-` and `_` |
| `NOUI_TEST_SKIP_TASK_RECONCILE` | when the first character is `1`, skip the startup sign-in task reconciliation. Use it for a real-window UI test with temporary data and scan directories so the test cannot remove or rewrite the account's real task |

`NOUI_DATA_DIR` and `NOUI_SCAN_ROOT` together are what keep a test away from real
shortcuts. Neither is documented as a user feature; they exist so the program can be
exercised in a temporary directory.

## Command-line test modes

| Command | What it does |
|---|---|
| `--screenshot <png> [--theme light\|dark] [--about] [--query <text>] [--scroll <px>] [--focus <n>]` | renders the window off-screen to a PNG |
| `--capture <png>` | shows the real window, grabs it, exits |
| `--preview [--query ...] [--focus ...] [--scroll ...] [--about]` | opens the window in a test state |
| `--dump <txt>` | scans and writes the classification, twice: raw and in display order |
| `--selftest` | hides and unhides a fixture entry and verifies the invariants |
| `--crash-test` | faults on purpose, to exercise the crash handler |
| `--stop-instances` | test helper: force-stops other processes running this exact executable (across sessions), then exits; it changes no mode, task or data |

`--screenshot` never shows a window and is safe on a build server, provided the data
directory is temporary. `--capture` and `--preview` run the start-up reconciliation, so a
temporary data directory is required unless you want them to touch the task and the
watcher. For a real-window UI test that must leave the sign-in task alone, set
`NOUI_TEST_SKIP_TASK_RECONCILE=1` as well as the temporary data and scan directories.

The installed cleanup's cross-session stop cannot be exercised from one session: use two
logged-on accounts (with one switched away) and run `--cleanup` while both have a copy.
`--stop-instances` drives the same process-enumeration/termination helper by hand; it
changes no mode, task or data.

## Cursor regression

`tools\test-ui-cursor.ps1` launches temporary copies in `--preview` mode with a fixture
Start menu and temporary data, then drives the real pointer with Win32 calls. It checks
that the search text shows the I-beam, the clear X shows the arrow, the same right-hand
spot becomes an I-beam once the X is gone, both the filter flyout and the About card
suppress the I-beam behind them, and closing each overlay restores the I-beam. It sets
`NOUI_TEST_SKIP_TASK_RECONCILE=1`, so the account's real sign-in task is not touched.

The script needs an interactive desktop (run it from a normal PowerShell session, not a
service) and expects the build in `build\NoUninstallIcon.exe` unless `-Exe` is given.
It restores the pointer position and closes its preview windows afterwards.
The rule it is testing is described under [The edit cursor](win32-notes.md#the-edit-cursor).

## Icon-loading regression

`tools\test-icon-load.ps1` creates six temporary shortcuts and runs a real `--capture`
window against them with logging enabled. It checks that the process exits with code 0,
writes a non-empty PNG, scans the six shortcuts, performs exactly one shell-provider
warm-up, reports no icon failures, and leaves no crash report. The capture path also
exercises `WM_DESTROY` stopping and joining the icon pool. It sets
`NOUI_TEST_SKIP_TASK_RECONCILE=1` and uses temporary data and scan directories.

Like the cursor test, it needs an interactive desktop and expects
`build\NoUninstallIcon.exe` unless `-Exe` is given. `-KeepTemp` leaves the fixture,
capture and log behind for inspection.

## A self-test run

```bat
set NOUI_DATA_DIR=%TEMP%\noui
set NOUI_SCAN_ROOT=%TEMP%\noui\menu
mkdir %TEMP%\noui\menu
copy "C:\ProgramData\Microsoft\Windows\Start Menu\Programs\*.lnk" %TEMP%\noui\menu\
NoUninstallIcon.exe --selftest
type %TEMP%\noui\selftest.txt
```

The self-test checks two things, and reports each step:

1. a fixture shortcut is hidden and then unhidden — the hidden bit really is set, and
   when it is cleared the attributes match what they were before;
2. a shortcut that was **already hidden by something else** is adopted and released —
   it must stay hidden, and must end up unmanaged, because this tool never claimed it.

`RESULT: mismatch` and exit code 1 mean one of them failed; the report shows the
`bit=`, `managed=` and `record=` values that decided it.

## Session gating (locked / switched-away sessions)

`tools\test-session-gate.ps1` starts watcher fixtures in temporary data and Start menu
directories and checks the watcher's state machine:

1. an inactive session skips the first apply, and file events while it stays inactive
   do not apply;
2. becoming active catches up once, including records added while inactive;
3. a stop request is still handled while inactive;
4. the real WTS query path still sees the current unlocked session as active;
5. a malformed session-state fixture falls back to the real WTS query instead of
   silently taking the watcher out of service.

```powershell
powershell -ExecutionPolicy Bypass -File tools\test-session-gate.ps1
```

The script needs `build\NoUninstallIcon.exe` and copies it into `%TEMP%` before running
it. It does not need elevation, does not lock the desktop, and does not touch the real
instance's IPC, task or Start menu: each fixture gets its own `NOUI_DATA_DIR`,
`NOUI_SCAN_ROOT` and unique IPC suffix.

Not covered by this script: the actual `WTS_SESSIONSTATE_LOCK` value the system returns
while the desktop is locked, the disconnected state after a fast user switch, and
multiple concurrent active sessions (Windows Server / RDP). Those still need a real
lock / a second logged-on account.

## What a headless session cannot verify

These need a real desktop and were verified by hand only:

- the tray icon appearing, and every click on it (the shell's delivery, the version-4
  protocol, the menu anchor);
- the notification-area behaviour after an Explorer restart;
- elevation, including whether a command-line run can post to an elevated window;
- how Windows 10 paints the window when Mica is refused;
- DPI changes on a multi-monitor setup;
- what a screen reader actually announces;
- real `SetFileAttributesW` outcomes for the all-users Start menu, which depend on the
  machine's ACLs;
- a Task Scheduler run for a domain or Microsoft account.
- a standard account that enters an administrator's password at UAC (the process token
  is the administrator, the session user is the standard account): that the data,
  scanned Start menu and prompt use the session user, and that the task registered for
  the standard user actually starts at that user's next sign-in;
- that such a task, run with the standard user's own token, reaches only user-scope
  records and never the all-users Start menu.
- real locked, switched-away or multi-session WTS states. The gating state machine is
  covered with the simulated session state; the WTS predicates themselves still need a
  real lock and a second logged-on account.

Anything that depends on these should be verified by hand before a release.

## A five-minute manual pass

1. Open the window. The list fills; the header counts match the rows.
2. Search for something; the list filters; clearing restores it.
3. Hide one shortcut. The checkbox appears checked, the Start menu entry disappears, the
   toast offers Undo.
4. Undo. The entry comes back; no second Undo is offered.
5. Scroll into the second group and press `Up` until the first row of that group is
   focused. It must be fully visible, not half under the group header.
6. Hold `PgDn` to the bottom and `PgUp` back. The same rows come back; nothing is skipped.
7. Right-click a row, then right-click the pinned group header. The second click must not
   open a menu for the row hidden under it.
8. Switch the mode to *Watch*: an icon appears in the notification area without a UAC
   prompt. Switch to *Silent*: it disappears while the watcher keeps running. Switch to
   *Off*: the watcher exits (Task Manager).
9. Tray menu → *Quit*: the window closes first, then the icon disappears.
10. Sign out and back in with mode *Once*: the shortcut is hidden once, and no process
    stays behind.
11. Run `Reset.cmd` from the portable archive: every hidden shortcut comes back, the
    sign-in task is gone (`schtasks /query /tn NoUninstallIcon-AutoHide-<user SID>`), and the tray
    icon is gone with it.
12. Hover the search field: the text area shows the I-beam. Type a query and hover the
    clear X: it shows the arrow. Clear the query without moving the pointer: the same
    right-hand spot is now editable text and shows the I-beam. Open the filter flyout
    or About while the pointer is over the field: the arrow must replace the I-beam
    immediately, and closing the overlay must bring the I-beam back.
