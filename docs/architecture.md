# Architecture

This document describes how the program is put together: the processes it runs, the
one piece of state they share, the rules that keep them from fighting, and where each
responsibility lives in the source.

For the user-facing description see the [README](../README.md); for the file formats
see [state-file.md](state-file.md); for the Win32 details see
[win32-notes.md](win32-notes.md); for the drawing layer see [internals.md](internals.md).

## The one sentence version

`state.dat` says which shortcuts should be hidden and which mode the program is in;
everything else — the window, the watcher, the tray icon, the sign-in task — is derived
from that file and can be rebuilt from it.

## Actors

| Actor | Lifetime | Owns |
|---|---|---|
| **Window** (`NoUninstallIcon.exe`) | user starts it, it exits when the window closes | the UI, the scheduled task, the decision whether a watcher should exist |
| **Watcher** (`--background`) | from sign-in (via the task) or started by the window | the tray icon, the file attributes of hidden shortcuts |
| **Command-line runs** (`--apply`, `--restore`, `--cleanup`, `--dump`, `--selftest`, `--screenshot`, `--capture`) | one shot | whatever the mode does, then exit |
| **Sign-in task** (`NoUninstallIcon-AutoHide-<user SID>`, one per account) | until removed | nothing by itself; it starts one of the above at sign-in |
| **Explorer** | always | paints the tray icon, delivers its clicks |

The window and the watcher are separate processes on purpose; the reasoning and the
measured cost are in the README's *Why there are two processes*. The practical
consequence is that everything below exists only because of that split.

## Modes and what they derive

`state.dat` stores one of four modes. The mode decides which of the other things must
exist; they are never configured independently.

| Mode | Sign-in task | Watcher | Tray icon |
|---|---|---|---|
| Off | removed | none | none |
| Once | `--apply` | none | none |
| Watch | `--background` | one | one |
| Silent | `--background` | one | none |

A watcher started with `--no-tray` never shows an icon whatever the mode says; that is
a manual override, not a fifth mode.

## The shortcut state model

A shortcut is described by three independent facts, and confusing them is the main
source of bugs in tools like this:

1. **What the user wants** — `desiredHidden` in the record, shown as the checkbox.
2. **Whether this tool manages it** — a record exists for it.
3. **What the file system says right now** — the `FILE_ATTRIBUTE_HIDDEN` bit.

That gives three visible states:

| Checkbox | Badge | Meaning |
|---|---|---|
| checked | — | hidden by this tool |
| unchecked | — | visible, not managed by this tool |
| unchecked | "hidden elsewhere" | hidden, but not by this tool (an installer, a GPO, the user) |

The `originalAttributes` field in each record is what makes the third case safe: when
unhiding, the program restores the bit that was there **before** it ever touched the
file, so a shortcut that someone else hid stays hidden.

## Transactions: the state lock

Every load → modify → save sequence holds `StateLock` (`src/store.h`), otherwise two
processes rewriting a file would erase each other's work. It has two levels:

| Level | Object | Scope | Wait |
|---|---|---|---|
| session | mutex `Local\NoUninstallIcon.StateFile` | this logon session | 2.5 s |
| files | byte-range lock on `<user data>\state.lock` | every session and every machine sharing that data directory | 25 × 100 ms |

The named mutex alone is not enough: it is per session, while the per-user files
(`user-records.json`, `settings.json`) are per user and, in portable mode, can live
on a share. The file lock covers only that per-user data directory.

**Accepted limitation: `machine-records.json` has no cross-account write lock.**
`Store::Save()` rewrites all three files, and the lock above is per account. Two
accounts whose windows both save at the same time could therefore let the later save
drop an all-users record the other just wrote. This is not fixed by decision: a
desktop has only one active interactive session at a time, so its records cannot be
changed from two accounts simultaneously, and watcher processes never save
(`ApplyDesired` deliberately does not), so watcher-vs-watcher cannot trigger it. Each
file is still written atomically (temp file + replace), so the cost would be a lost
record, not a damaged file. Two full watchers hiding the same read-only all-users
shortcut at once can likewise lose its read-only bit; the hidden bit itself is
idempotent. That requires two active full watchers on the same shortcut (a
multi-session server, or the brief session-switch window), not a desktop scenario.

Three rules make the lock safe to use:

- **Reload under the lock.** A guarded writer calls `Store::Load()` after acquiring,
  because the in-memory copy is otherwise as old as the process.
- **Fail closed.** If the lock cannot be taken the operation is abandoned with a log
  line (and, in the window, an error toast) rather than writing unprotected.
- **Nested use shares the outer file lock.** `HandleUndo` takes the lock and then calls
  `HandleToggle`, which takes it again. The mutex is recursive; a byte-range lock is
  not, so a `thread_local` depth counter lets the inner acquisition skip the file lock
  and share the outer one. Releasing is based on what the object owns, not on the
  counter, so a future non-nested use cannot leak it.

## Ordering: intent before effect

A hide is written to disk **before** the attribute changes:

1. create the record (`desiredHidden = false`) and save it,
2. set `FILE_ATTRIBUTE_HIDDEN`,
3. set `desiredHidden = true` and save again.

If the process dies between 1 and 2 the record says "not hidden" — harmless, and the
row can simply be hidden again. If it dies between 2 and 3 the shortcut is hidden **and
the record exists**, so it can still be released. Without step 1 there would be a
window in which a shortcut is hidden with nothing remembering it. Group hides do the
same thing once for the whole batch instead of once per row.

Every change that cannot be persisted is undone and reported: the attribute is put
back, the record is dropped or kept as appropriate, and the toast says the state file
could not be written.

## Signalling between processes

| Object | Type | Purpose |
|---|---|---|
| `Local\NoUninstallIcon.State` | shared memory, `{LONG version; LONG mode;}` | carries the mode |
| `Local\NoUninstallIcon.Changed` | manual-reset event | "the mode changed, go and look" |
| `Local\NoUninstallIcon.MainWindow` | mutex | one window |
| `Local\NoUninstallIcon.Background` | mutex | one watcher |
| `Local\NoUninstallIcon.StateFile` | mutex | the state transaction |
| `Local\NoUninstallIcon.Elevating` | mutex | one elevation request in flight |

The broadcast carries the **mode only**. The records are too large to send and are read
from disk by whoever needs them.

These names are session-local. Installed cleanup and Setup therefore cannot signal a
copy in another signed-in session with them: they also find and terminate running
copies by executable path/image name. A portable copy keeps its per-session boundary by
design; multiple copies are not isolated (see state-file.md).

Two details matter:

- The event is **manual-reset**, and the reader clears it *before* reading the mode.
  A publish that lands during the read sets it again, so the change is not lost.
- The section and the event are created with an explicit descriptor
  (`D:(A;;GA;;;WD)S:(ML;;NW;;;LW)`) so a medium-integrity command-line run — the
  uninstaller's `--cleanup`, for example — can still open what an elevated window
  created. Without that, its "Off" publish would silently fail.

## Reconciliation

Nothing polls. Things are put right when one of these happens:

| Trigger | Who acts | What it fixes |
|---|---|---|
| Window start-up | window | installs, removes or rewrites the sign-in task to match the mode **and this executable**, publishes the mode, starts a watcher if the mode wants one and none is running |
| Mode change | window → watcher | the watcher adds or removes its icon, or exits; no process is restarted |
| Directory change | watcher | reloads the state file and re-applies |
| Watcher start-up | watcher | exits at once if the stored mode is Off or Once |
| `TaskbarCreated` | watcher | re-adds the icon after Explorer restarts, but only when it should be visible |
| Tray *Quit* | watcher | closes the window first, then exits; the mode is left alone |
| Uninstall | `--cleanup` | closes this session's window, publishes Off, requires the current-session watcher to leave, terminates copies in other sessions (installed mode), removes every account's task, restores every record (other accounts' user records included), then deletes every account's data directory; Setup also force-closes other running copies before replacing the executable |

The rules these follow:

- **Repairs never change the mode.** Re-adding an icon or starting a missing watcher is
  derived work; only the dropdown and the uninstaller touch the mode.
- **The window owns the task; the watcher never writes it.**
- **The watcher never saves the state file.** It loads and applies; saving from there
  would rewrite settings it does not own.

There is no third watchdog process. A watcher that dies while the window is closed is
only noticed at the next start-up or the next sign-in.

## Threads

| Process | Thread | Does |
|---|---|---|
| window | UI | drawing, input, every state mutation |
| window | scan | enumerates the Start menu, then exits its work and is joined |
| window | icon cache | decodes shell icons |
| window | start-up reconciliation | one task operation, then exits |
| window | autostart worker | one task operation per mode change |
| watcher | main | message loop, tray window, mode changes |
| watcher | two notify threads | one per Start menu tree, wait for changes and re-apply |

The state lock is taken by the UI thread and by the watcher's notify threads. The
watcher also has a process-local `applyMutex` so the two notify threads never apply
concurrently.

## Modules

| File | Responsibility |
|---|---|
| `src/main.cpp` | command line, elevation, single instance, mode dispatch |
| `src/app.cpp` | orchestration: handlers, reconciliation, the watcher loop, the command-line modes |
| `src/ui.cpp` | the window: layout, drawing order, input, hit testing, focus, popups |
| `src/paint.cpp` | drawing primitives on a Direct2D device context |
| `src/gfx.cpp` | D3D11 + Direct2D + DirectComposition device, swap chain, Mica |
| `src/scanner.cpp` | Start menu enumeration, uninstall heuristics, sort keys |
| `src/model.cpp` | filtered rows, counts, focus movement |
| `src/store.cpp` | `state.dat` parse/save, atomic write, `StateLock` |
| `src/apply.cpp` | the one place that sets or clears the hidden bit |
| `src/autostart.cpp` | the scheduled task |
| `src/tray.cpp` | notification-area icon, menu, clicks |
| `src/session.cpp` | shared section + event |
| `src/i18n.cpp` | language files, system-locale resolution |
| `src/a11y.cpp` | UI Automation provider |
| `src/crash.cpp` | unhandled-exception filter and dump |
| `src/util.cpp` | paths, files, logging, elevation check, formatting |

Roughly 7 300 lines of C++ across 32 files, including headers; no third-party
dependencies, statically linked C runtime.

## Failure philosophy

There is no silent fallback. A failed save is undone and reported; a watcher that
could not start is reported; a state file that cannot be parsed is left alone and the
program refuses to overwrite it; a language that cannot be written is rolled back in
the interface. The log is off by default, so the user is told rather than told to go and
read a file.

## Walkthroughs

Two sequences, end to end, naming the step and where it lives.

### Hiding one shortcut

| # | Step | Where |
|---|---|---|
| 1 | A click on a row resolves to a row index and to "should be hidden" | `OnLeftDown`, `RowAtPoint` — see [internals.md](internals.md) |
| 2 | The handler takes the state lock and reloads the file | `App::HandleToggle` |
| 3 | The attributes are read, and the record is found or created | `ReadAttributes`, `Store::Ensure` |
| 4 | A **new** record is saved first, with `desiredHidden = false` | [state-file.md](state-file.md) |
| 5 | `FILE_ATTRIBUTE_HIDDEN` is set on the file itself | `apply.cpp` |
| 6 | On success the record is marked hidden and saved again | `Store::Save` |
| 7 | On failure the attribute is put back, the record is dropped or kept, and a toast says why | `App::HandleToggle` |
| 8 | The list is rebuilt, the toast offers Undo, the change is announced | `RebuildDisplay`, `MainWindow::Announce` |
| 9 | The watcher notices the attribute change, reloads, and re-applies nothing (it is already hidden) | [Reconciliation](#reconciliation) |

The file is hidden *before* the UI says so, and the record is written *before* the file
is touched. Every step either completes or is undone.

### Switching the mode

| # | Step | Where |
|---|---|---|
| 1 | The dropdown shows the new value immediately, optimistically | `ShowAutostartMenu` |
| 2 | The scheduled task is installed, removed or rewritten on a worker thread | `autostart.cpp` |
| 3 | The result arrives as `WM_APP_AUTOSTART_DONE` | `ui.cpp` |
| 4 | The completion takes the state lock, reloads, writes the mode, saves | the `autostartDone` callback |
| 5 | If the save failed, the task is put back in line with the stored mode and the dropdown is reverted | the same callback |
| 6 | The mode is published to the shared section and the event is set | `session.cpp` |
| 7 | A watcher is started if the mode wants one and none is running | `ShellExecuteW` in `app.cpp` |
| 8 | The running watcher reads the mode: shows or hides its icon, or exits | `App::RunWatch` |

Switching between *Keep watching* and *Watch (no tray icon)* does not restart the
watcher: it adds or removes its own icon.

## Glossary

| Term | Meaning here |
|---|---|
| **record** | one line of `state.dat`, describing one managed shortcut |
| **adoption** | creating a record for a shortcut this tool has not handled before; this is also when its original attributes are captured |
| **intent record** | a record written with `desiredHidden = false` before the file is touched, so an interrupted hide cannot orphan the shortcut |
| **orphan** | a hidden shortcut with no record — the state most of this program exists to prevent |
| **watcher** | the `--background` process; it owns the tray icon and the attribute writes |
| **resident** | the window or the watcher, as opposed to a one-shot command-line run |
| **transaction** | one load → modify → save sequence under the state lock |
| **reconcile** | bring the derived things (task, watcher, icon) in line with the stored mode, without changing the mode |
| **sticky header** | the group header painted at the top of the list once its own row has scrolled away |
| **mode** | Off, Once, Watch or Silent, stored in `state.dat` — the only thing the processes share |
