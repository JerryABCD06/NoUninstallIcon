# Known issues and accepted limits

Status for 0.3.0, 2026-12-28. This collects things that are known and deliberately not
fixed, or that still await a decision. It is not a claim that everything else is perfect;
`docs/testing.md` separately lists what a headless session cannot verify.

## Open, awaiting a decision

### The uninstaller continues after `--cleanup` fails

`CurUninstallStepChanged` in `installer/setup.iss` runs the installed exe's `--cleanup`.
When that returns non-zero it shows `CleanupFailed` (unless the uninstall is silent) and
logs the code, then lets Inno continue with the uninstall. The cleanup itself now leaves
tasks, records and data alone on failure, so the program files can go while the data that
could undo the hidden shortcuts remains. Possible next steps are to abort the uninstall
or to keep the program files when cleanup failed; this has not been decided.

### Startup task reconciliation can race a very fast mode change

The startup thread in `App::RunGui` captures `savedMode`, then compares or rewrites the
sign-in task without holding `StateLock`. A mode change made immediately after the window
appears runs its own task correction. The task can therefore briefly describe the old
mode; the next window start reconciles it. Low probability, not fixed.

## Documented behaviour / accepted by decision

### `--restore` vs the window's Restore all

An installed `--restore` calls `RunRestoreAll`: it restores other accounts' user records
as well as the shared machine records, drops records whose shortcut file is missing
(cleanup semantics), and needs elevation for the other profiles and all-users files. The
window's Restore all calls `HandleRestoreAll`: it handles this account's user records and
the shared machine records, does not touch other accounts' user records, and keeps
missing records. The README command table and the note after it document this. Behaviour
was not changed.

### Another account has only `user-records.json.bak`

Cleanup now reports that record file as unreadable and preserves the data directory; it
does not restore from the backup itself. That account's own launch recovers from `.bak`.
Full cleanup-time backup recovery was not implemented.

### Portable copies are per folder, not per account

A portable copy's settings and user records are shared by every Windows account that
runs that copy, and a saved Watch mode is read by another account's GUI start-up. Multiple
portable copies, or an installed copy beside a portable one, share the session IPC names
and the per-account sign-in task name. One copy is intended for one account and only one
copy per account/session is supported. This was accepted as out of scope and is documented
in the README and `docs/state-file.md`; no per-account/per-copy isolation code was added.

### Cross-account writes to `machine-records.json`

`Store::Save()` rewrites all three files while the state lock is per account. Two
accounts saving at once could lose an all-users record. Accepted: a desktop has one active
interactive session at a time and watcher processes never save. Details in
`docs/architecture.md`, "Transactions: the state lock".

### Two full watchers and a read-only all-users shortcut

Two full watchers (multi-session server or the brief session-switch window) hiding the
same read-only shortcut at once can lose its read-only attribute; the hidden bit is
idempotent. Accepted, not fixed.

## Verified by hand after the audit

- Installed cross-session cleanup: on 2026-12-28, with three accounts, uninstalling from
  one account force-closed the copies running in the other two accounts as intended. The
  same-path enumeration/termination helper was also exercised in one session with
  `--stop-instances`.

## Verification still owed

- The Setup **upgrade** force-close path (taskkill by image name) was not separately
  confirmed with a copy running in another account; only the cleanup path was.
- A standard account's borrowed-shell autostart task: that Task Scheduler accepts the
  B principal registered from A's elevated token and that it actually starts at B's next
  sign-in with the expected (standard) run level.
- Fast user switch (`WTSDisconnected`) and multiple simultaneous active sessions
  (Windows Server / RDS); the real lock screen (`WTS_SESSIONSTATE_LOCK`) was verified by
  hand on 2026-12-28.
