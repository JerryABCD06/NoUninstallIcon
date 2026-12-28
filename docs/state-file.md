# Files and formats

Everything the program persists, where it lives, and how it is written. If a file is
not listed here, the program does not create it.

## Where the data lives

| What | Installed | Portable / `NOUI_DATA_DIR` override |
|---|---|---|
| user records, settings | `%LOCALAPPDATA%\NoUninstallIcon\` | `<data dir>\` |
| machine records | `%ProgramData%\NoUninstallIcon\` | the same `<data dir>\` |

The records are split by the scope of the shortcut they describe:

- **machine records** — for shortcuts under the all-users Start menu
  (`%ProgramData%\Microsoft\Windows\Start Menu\Programs`), shared by every account;
- **user records** — for shortcuts in the current user's own Start menu
  (`%APPDATA%\Microsoft\Windows\Start Menu\Programs`).

An installed copy keeps the machine records in ProgramData, so every account sees the
same ownership ("hidden by this tool") for a shortcut that is shared by all accounts.
A portable copy, and a run with `NOUI_DATA_DIR` set, keep all three files together in
one self-contained directory: nothing outside it is touched.

A portable data directory belongs to the **copy**, not to a Windows account: if several
accounts start the same portable copy, its settings and user records are shared. One
portable copy is intended for one account. Multiple portable copies, or an installed copy
next to a portable one, are not isolated: the session IPC names and the per-account
sign-in task name are shared. This is a documented limit, not a supported mode.

Portable mode is chosen when a file named `portable` sits next to the executable. If
its `data\` is not writable the program falls back to the user profile (and then uses
the installed layout).

The data directory is created on demand. Nothing is created at start-up just to hold a
file that would never be written.

### A standard account that elevated with an administrator's password

The per-user identity follows the **user logged on to the session**, not the user SID in
the process token. When a standard account answers UAC with an administrator's password,
the process token is the administrator's (`runas` starts the program under those
credentials), but the session is still the standard account's. In that case
`EffectiveUser()` marks the process as *borrowed* and the per-user pieces follow the
session user:

- `%LOCALAPPDATA%\NoUninstallIcon` (user records, settings, log) is the session user's;
- the scanned user Start menu is the session user's profile's Start menu;
- the sign-in task is `NoUninstallIcon-AutoHide-<session user SID>` and its principal
  and logon trigger are the session user.

Machine records in ProgramData and the all-users Start menu stay shared by every account.
The task created for a standard user runs with a standard token, so its watcher has no
rights over all-users shortcuts: it applies only user-scope records, watches only the
user's Start menu, and `--apply` skips machine records. Enabling automatic hiding in a
borrowed-token session first shows a confirmation; Cancel leaves the mode unchanged.
The same user-scope limit applies to any watcher or `--apply` run without elevation.

## The three files

```
%LOCALAPPDATA%\NoUninstallIcon\user-records.json       — this user's records
%ProgramData%\NoUninstallIcon\machine-records.json   — all-users records
%LOCALAPPDATA%\NoUninstallIcon\settings.json          — this user's settings
```

All three are UTF-8 JSON, written with two-space indentation and a trailing newline.
A machine record's file and a user record's file have the same grammar. The file is
only where the record is stored: on load the scope is derived again from the path
(`FOLDERID_Programs` → user, `FOLDERID_CommonPrograms` → machine, the
`NOUI_SCAN_ROOT` fixture directory counting as the user root). A record found in the
wrong file is corrected to the path's scope (logged) and the next save moves it
there. A path under neither root keeps the scope of the file it was read from.

`state.dat` from 0.2.0 and earlier is **not read**. It is left where it is, ignored.

### `user-records.json` / `machine-records.json`

```json
{
  "version": 1,
  "records": [
    {
      "path": "C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\7-Zip\\7-Zip File Manager.lnk",
      "desiredHidden": true,
      "wasHidden": false
    }
  ]
}
```

A record holds only the criteria:

| Field | Meaning |
|---|---|
| `path` | the shortcut's absolute path — **the identity of the record**. Compared case-insensitively (as Windows compares paths). A renamed or moved shortcut no longer matches; its old record is an orphan. |
| `desiredHidden` | `true` if the user wants this shortcut hidden (the watcher re-applies it). |
| `wasHidden` | whether the file was already hidden **before this tool first touched it**. Restoring puts it back to this state. |

There is no stored key (it is derived from `path` with `NormalizePathKey`), no display
name, no target, no timestamps and no whole attribute word: those were display data,
could be re-read from the shortcut, or were never a judgment. A record with fewer
required fields, or a field of the wrong type, makes the file damaged.

`"records"` is sorted by the normalised path when saved. The file is written even
when the array is empty. A record exists only for a shortcut this tool has claimed.

### `settings.json` (per user)

```json
{
  "version": 1,
  "language": "zh-Hans",
  "autostart": "watch",
  "filter": "hidden"
}
```

- `language` — a language code; omitted = follow the system UI language.
- `autostart` — `off`, `once`, `watch` or `silent`.
- `filter` — `none`, `hidden`, `uninstall` or `user`.

Missing optional fields take their defaults (`off`, `none`, follow the system).

### Version and unknown fields

`version` is `1` for these files. A reader ignores fields it does not know (a later
minor version may add some). A file whose `version` is **greater** than the program
knows is never read and never overwritten: saving is refused for that run (the same
read-only state as a damaged file). A missing or unknown-lower version is damage.

### Writing

Every file is written the same way, never in place:

1. the document is serialised into a string,
2. written to `<name>.<pid>.tmp` and flushed,
3. the previous file is copied to `<name>.bak` — unless the data that was loaded came
   from the backup, in which case copying the damaged primary would destroy the only
   good copy,
4. the temporary file replaces the primary with `MoveFileEx(..., MOVEFILE_WRITE_THROUGH)`.

`Store::Save` writes `settings.json`, then the two records files. The result is that a
reader sees either the old file or the new one, never a half one, and that a backup is
only replaced by a primary that was known to load.

### Reading

`Store::Load` reads all three files (with the backup fallback for each). For one file:

| Situation | Result |
|---|---|
| neither file exists | first run: empty, writes allowed |
| the primary parses | normal |
| the primary fails, the backup parses | recovered, and the backup is protected from being overwritten by the damaged primary |
| a file is from a newer version | read-only: nothing is written over it |
| both files fail | `readOnly_` is set: `Save` refuses, so none of the files is touched |

The last case is a deliberate refusal to work rather than a guess. It shows up as a
program that starts with an empty list and refuses to hide anything, with the reason in
the log if logging is on.

## `state.lock`

A zero-byte file next to the user's data, created on demand, used for the cross-session
byte-range lock described in [architecture.md](architecture.md). It holds no data. It
is safe to delete while the program is not running; it is never deleted by the program.

## `log.txt`

Off by default. Written only when `--log` is passed or `NOUI_LOG` is set to anything
other than `0`.

- Append-only; one line per event, `YYYY-MM-DD HH:MM:SS  text`.
- Deleted (not trimmed) when it is found to be larger than 1 MB at the first write of a
  process.
- No cross-process lock: the window and the watcher can both append, and a line can be
  lost or awkwardly interleaved. This is a debugging tool, not an audit trail.

## `selftest.txt`

Written by `--selftest` next to the user's data: what the fixture run did and
`RESULT: ok` or `RESULT: mismatch`. The exit code carries the same verdict.

## Crash files

Written by the unhandled-exception filter, independently of logging:

| File | Content |
|---|---|
| `crash-YYYYMMDD-HHMMSS.dmp` | a minidump of the faulting process |
| `crash.txt` | exception code and the faulting address |

They land in the user data directory. In portable mode this is still
`%LOCALAPPDATA%\NoUninstallIcon\` — the dump path does not follow the portable marker;
that is a known inconsistency, not a feature.

## What is not stored anywhere

- Window size, position and scroll offset.
- The search text.
- Which row had focus.
- The theme (it follows Windows).

The window always opens at its default size, with an empty search box.
