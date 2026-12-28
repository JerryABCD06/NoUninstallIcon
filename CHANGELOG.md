# Changelog

Notable changes, newest first. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the version numbers follow
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.3.0] - 2026-12-28

### Changed

- **The records are split by scope and stored as JSON.** Records for shortcuts in the
  all-users Start menu now live in `%ProgramData%\NoUninstallIcon\machine-records.json`;
  a user's own shortcuts' records in `%LOCALAPPDATA%\NoUninstallIcon\user-records.json`;
  the per-user settings (language, autostart mode, filter) in `settings.json`. A
  portable copy keeps all three in its `data\` directory. A shortcut hidden by one
  account in the shared menu is now "hidden by this tool" for every account instead of
  "hidden by another tool".
- **A record is only its criteria**: `path` (the identity), `desiredHidden` and
  `wasHidden`. No stored key, display name, target, timestamps or whole attribute
  word. Each file has a `version` (1); unknown fields are ignored and a file from a
  newer version is left read-only. The old `state.dat` is not read and not migrated.
- **Only the active, unlocked session's watcher applies.** Inactive sessions idle (no
  Apply, file events dropped). On becoming active it reloads the records and catches
  up once. Session state comes from `WTSConnectState` plus the session lock flag
  (`WTSSessionInfoEx`).
- **A record's scope comes from its path, not from the file it was found in.**
  `StartMenuScopeOfPath` compares against `FOLDERID_Programs` / `FOLDERID_CommonPrograms`
  (the NOUI_SCAN_ROOT fixture root counts as user). A record in the wrong records file
  is corrected on load (logged) and the next save moves it to the right one.
- **`--cleanup` deletes the data for every account.** After the restore has succeeded it removes
  the data directories of the current user, of ProgramData (the machine records) and of
  every other profile found through ProfileList. A failed restore leaves the data alone.
  Reset.cmd now says the data (not only the program files). A portable copy (or the
  NOUI_DATA_DIR override) stays self-contained: it restores only its own records,
  removes only this account's task and deletes only its own data directory.
- **Autostart tasks are per account.** The task is `NoUninstallIcon-AutoHide-<user SID>`
  instead of one fixed name, so a second user enabling autostart no longer overwrites
  the first user's task. Uninstall / Reset removes every account's task and restores
  the other accounts' `user-records.json` records as well (enumerated from the
  ProfileList registry key).
- **A borrowed administrator token no longer takes over a standard account's identity.**
  When a standard account elevates with an administrator's password, the process token
  is the administrator's but the session belongs to the standard account. The data
  directory, settings, user records, scanned user Start menu and the sign-in task's
  name/principal now follow the user logged on to the session. The all-users Start
  menu and machine records stay shared, as before.
- **Standard-account monitoring is limited to that user's shortcuts, with confirmation.**
  In the borrowed-token case, enabling automatic hiding shows a confirmation naming the
  user; OK enables it and Cancel changes nothing. A task registered for a standard
  account runs without administrator rights, so its watcher (and `--apply`) applies only
  user-scope records and watches only the user's Start menu. All-users shortcuts still
  need a watcher started by an administrator account.
- **All-users shortcuts are marked in the list.** A shortcut from the all-users Start menu
  shows the Fluent `People` glyph (Segoe Fluent Icons `E716`) immediately to the right of
  its title, at the title's 14 DIP size and in the secondary text colour (`textDim`), with
  a 1 DIP downward optical correction so its baseline matches the title; the title is
  trimmed first to leave the 6 DIP gap. The marker is visual only; the row's UIA HelpText
  now names the "all users" scope for screen readers.
- **Upgrading from 0.2.0 or older.** The installer notices the old installation, asks
  (in every installer language) whether to continue, and on Yes runs the old
  uninstaller silently — which runs the old exe's `--cleanup`, restoring every
  shortcut it hid and removing the sign-in task — before installing fresh. Fallback:
  the old exe's `--cleanup` hook. Paths come from Inno's `{app}`/`{uninstallexe}`.

### Fixed

- **The first shortcut icons no longer randomly stay blank.** In a fresh process,
  concurrent first calls to `SHGetFileInfo` are unsafe: three workers starting together
  left the first batch partly without icons, and later calls could fail too (observed
  errors 0, 298 and 15106). A plain delay did not help; one serialized call before the
  workers fanned out did. Every worker now passes through a once-per-process serialized
  warm-up on the app's own executable before taking queue work. The warm-up runs on a
  worker so it cannot stall the window, and after it the three workers still load in
  parallel. Failures still return to the front of the queue for up to three retries and
  now write a log line; with the warm-up the startup race no longer consumes them.
- **`--capture` now exits with code 0.** It used to post WM_QUIT with the window still
  alive, so WM_DESTROY never stopped the icon workers; their joinable threads then made
  destruction call std::terminate. The capture path now destroys the window, which
  stops and joins the pool on the normal WM_DESTROY path.
- **The text I-beam no longer leaks through the clear button or a modal overlay.**
  The cursor now follows the visible, clickable layer: while a query is present the
  clear X's 30 DIP hit area shows the arrow, the rest of the search field stays an
  I-beam, and the filter flyout or About card suppresses the I-beam everywhere behind
  it. Query changes, overlay transitions, drag end and capture loss refresh the cursor
  in place, so it no longer waits for the next mouse move. With no clear X, that same
  right-hand area is editable text and shows the I-beam.
- **A tray click no longer queues several elevation prompts.** Under the version-4
  notification protocol a physical double-click reports the first click as `NIN_SELECT`
  and then `WM_LBUTTONDBLCLK`; handling both called `openWindow` twice and each launched
  its own UAC prompt before the window existed. The v4 double-click message is now
  ignored (legacy shells still use it). In addition, a non-elevated launch holds a
  per-session "elevation in progress" mutex across the UAC wait, so further clicks while
  the prompt is up leave quietly instead of raising more prompts. The mutex is released
  after an answer or when the launcher dies (`WAIT_ABANDONED` is treated as ownership).
- **Uninstall / Setup stop running copies in other sessions too.** Installed `--cleanup`
  now terminates other processes running the same executable path (enabling
  `SeDebugPrivilege` when available) before removing tasks and restoring shortcuts; if
  any remain, it fails without touching tasks, records or data. Setup force-closes any
  copy still running after the session-local graceful stop and window close. The
  session-local mutex and mode event alone cannot reach another account's session.
- **Cleanup requires the current-session watcher to have actually left.** After publishing
  Off it now gives the watcher up to 10 seconds and verifies the background mutex is
  gone; if the watcher is still there it returns failure and leaves tasks, records and
  data alone instead of deleting the state while a watcher could still re-hide
  shortcuts. `--stop-watcher` uses the same 10-second window.
- **Cleanup no longer silently skips a backup-only user-records file.** If another
  account's `user-records.json` is gone but its `.bak` exists, the old path dropped that
  profile from the restore pass and could delete the backup with the data directory. It
  now reports the unreadable records and preserves the data; that account's own launch
  can recover the backup.

### Known limitations

- **No cross-account write lock for `machine-records.json`.** `Store::Save()` rewrites
  all three files and the state lock is per account, so two accounts saving at the same
  moment could let the later save drop an all-users record the other just wrote. This
  is accepted and not fixed: a desktop has only one active interactive session at a
  time, so records cannot be changed from two accounts at once, and watcher processes
  never save (so a watcher-vs-watcher race cannot cause it). Files are still written
  atomically; the cost would be a lost record, not a damaged file.
- **Two full watchers hiding the same read-only all-users shortcut at once** can lose
  its read-only attribute; the hidden state is still correct. This needs two active
  full watchers on the same shortcut (multi-session server, or the brief session-switch
  window), which is not a desktop scenario. Accepted and not fixed.
  See `docs/architecture.md`, "Transactions: the state lock".
- **Portable copies are per folder, not per Windows account, and multiple copies are not
  isolated.** A portable copy's settings and user records are shared by every account
  that runs that copy; settings saved in Watch mode are read at another account's GUI
  startup. Running an installed copy beside a portable one, or several portable copies,
  shares the session IPC names and the per-account sign-in task name. One portable copy
  is intended for one account, and only one copy per account/session is supported.

## [0.2.0] - 2026-12-24

### Added

- **Multi-selection in the list.** `Ctrl`+click toggles a row in or out of the selection,
  `Shift`+click selects the range from the anchor to the clicked row and
  `Ctrl+Shift`+click adds that range. With the keyboard: `Shift` + arrows / `PgUp` /
  `PgDn` / `Home` / `End` extends from the anchor; `Ctrl` + those keys only moves the
  focus; `Ctrl+Space` toggles the focused row; `Ctrl+A` selects every listed row (after a
  search: the matches); `Esc` clears the selection and leaves multi-selection.
  `Space` / `Enter` now act on the whole selection — all hidden → restore, otherwise
  hide (mixed → hide) — as one transaction: one toast, one undo step (the same
  `HandleToggleMany` the uninstall-group button uses). With several rows selected the
  context menu adapts to their state: *Hide N selected* only when all are shown, *Show N
  selected* only when all are hidden; a mixed selection gets *Invert N selected* on top
  of both (each item flips on its own, still one transaction with one undo step — the
  undo now keeps a state per key). The two open-location items are greyed out;
  right-clicking a row outside the selection selects only that row first. The selection
  is kept by shortcut key, so a rescan or a search reorder cannot
  point it at another row, and a filter drops what it no longer shows. The footer says
  "N selected" while more than one row is selected. While several rows are selected,
  each selected row gets an outline: grey for the rows that do not hold the focus, and the
  blue focus ring for the focused row. After a mouse click the blue ring is drawn only when
  that focused row is itself selected (Ctrl+click can leave a focused-but-unselected row);
  the keyboard focus ring on an unselected row is unchanged. While several rows are
  selected the footer shows a tri-state checkbox in front of "N selected": checked when
  all selected rows are hidden, empty when none is, a dash when they differ. Clicking it
  hides all selected rows from the empty or dash state (indeterminate -> checked, the
  Windows convention) and restores them all when checked. The mixed ("−") glyph is the
  WinUI Remove glyph (E738) in the same icon font and size as the check mark. While the
  box exists it is a keyboard stop right after the list: `Tab` from the list reaches it
  (`Shift`+`Tab` from Rescan comes back), `Space` / `Enter` toggle it, `Esc` returns to
  the list, and a click gives it the focus (the focus ring is drawn around it). It is
  published to UI Automation as a check box with a TogglePattern (Off / On /
  Indeterminate), named "N selected", with a HelpText saying what activating it will do.
  Bulk hide / show / invert now also announce the toast sentence to a screen reader.
  The focused list row now exposes the UIA SelectionItemPattern: IsSelected is true for
  rows in the selection, SelectionContainer points at the list, and Select /
  AddToSelection / RemoveFromSelection run the same helpers as Ctrl+Space / Ctrl+click.
  A selection flip raises the IsSelected property-changed event and
  ElementAddedToSelection / ElementRemovedFromSelection. Selection changes are spoken:
  Ctrl+click / Ctrl+Space say which row was selected or deselected (with its hidden
  state: hidden / not hidden / hidden by another tool) and how many are selected now;
  Shift ranges and Ctrl+Shift ranges say the count, Ctrl+A says all, Esc says the
  selection was cleared. The hidden state word stays attached to every item in single
  selection too.

- **The funnel button: four group-by views instead of a fixed split.** Next to the search
  box there is now a funnel icon button that opens a self-drawn Fluent flyout (title
  "筛选", four radio buttons): 不筛选 (one group, "快捷方式", every shortcut), 已隐藏
  (已隐藏 / 被其他方式隐藏 / 其他快捷方式), 卸载类 (卸载类 / 其他快捷方式) and 用户
  (当前用户（full name） / 所有用户 / 其他快捷方式). Empty groups are not drawn. The choice
  is saved in state.dat (`S filter ...`) and applied at startup. The flyout is a modal
  focus scope like the About card: Tab / arrows move among the four radios, Enter / Space
  applies, Esc closes; clicks outside dismiss. UIA: the button is an element, the flyout
  is a Pane "筛选" with four RadioButtons that carry SelectionItemPattern (IsSelected /
  Select). The 已隐藏 filter's 已隐藏 group and the 卸载类 filter's 卸载类 group carry the
  hide-all / restore action (the name says which); it applies to that group's currently
  shown rows. Grouping is recomputed on every model change (so hiding a row under 已隐藏
  moves it to the 已隐藏 group at once) and the focus follows the same shortcut key
  across the reorder. A UIA row name reads "{name}，{group}，{state}" — the shortcut's
  own name first, then the group label of the current filter, then the state (e.g.
  "卸载360极速浏览器X，已隐藏，已隐藏"); the group action button's
  accessible name follows filter and state.
- **UIA: the ListItem is no longer walked twice.** `Navigate`'s root-level child
  enumeration also returned `ListRow`, which is a child of `List`; the new filter button
  sits after it in the id order and was duplicated by the walk. Root loops skip
  `ListRow` and its siblings are empty, so every element is now reachable exactly once.

### Changed

- **The toast is a Fluent InfoBar-style card now.** It used to be an always-dark bar
  (`#1F1F1F` light / `#2C2C2C` dark, white text) — the Material snackbar look. It is now
  a theme-following neutral card (white in light, `dialogBg` in dark) with a 1 DIP
  `dialogStroke` border and a soft shadow, 48 DIP tall. On the left a 20 DIP severity
  disc with the glyph WinUI's InfoBar uses for it (Segoe Fluent Icons F13E / F13D /
  F13F; 22 DIP, ink centred then nudged 0.5 DIP left and 0.35 DIP up) — success: green + check,
  error: critical red + ✕, information: accent + plain i. Text is 13 DIP primary.
  Undo is a real button (accent text,
  hover fill, width measured from `toast.undo` in `toastUndoWidth_`); a 32 DIP ✕ close
  button sits at the right end. `ShowToast` gained a `ToastSeverity`
  (`Success` / `Info` / `Error`): error toasts are red, hide / restore successes green.
  The 6 s timer, Undo and click-blocking are unchanged (Undo's hit rect is a bit
  larger). Theme colours `toastBg` / `toastText` are replaced by `success` / `critical`.

- **The window's caption strip is gone; the system frame and its three buttons stay.**
  `WM_NCCALCSIZE` removes the caption strip and still leaves the invisible resize border
  out of the client on the left / right / bottom (`SM_CXSIZEFRAME + SM_CXPADDEDBORDER`),
  so the top 32 DIP (`kTitleBandHeight`) is ours: a blank band with the Mica backdrop
  showing through, the content laid out below it. `WS_CAPTION` is never removed — that
  is what keeps DWM drawing the real minimize / maximize / close buttons over the band,
  ending at the window's visible right edge; a client that covered the whole window
  rect instead left a 9 px gap to the right of the close button's hover fill.
  `WM_NCHITTEST` restores what the default frame would have hit-tested: the caption
  button cluster (`DWMWA_CAPTION_BUTTON_BOUNDS`, split in thirds) gives `HTMINBUTTON` /
  `HTMAXBUTTON` / `HTCLOSE`, the rest of the band is `HTCAPTION` (drag, double-click,
  system menu), the outer edge resizes. `DwmDefWindowProc` gets first claim on every
  message — that is what keeps the buttons' hover / press animation and the Snap
  Layouts flyout working. Maximized too the client gets the same invisible-border inset
  on the left / right / bottom; only the top overhang (the window rect above the work
  area) stays in the client — pulled in to the work area, DWM stops hit-testing the
  buttons there and they only show a tooltip. Without the inset the maximized content
  ran right up against the screen edges.

- **Clicking a row selects it; it no longer toggles.** The checkbox is the toggle now
  (clicked directly; its hit area is grown 4 DIP on each side), and a double click on the
  row toggles too. Double click no longer opens the shortcut's location — that stays in
  the context menu and on the Apps key. `Enter` toggles like `Space` instead of opening
  the location. This is the groundwork for multi-selection: a plain click has to be a
  selection gesture before it can carry a set of rows.

- **The footer text beside the tri-state box starts at the icon column** (`kIconLeft`, 64)
  instead of the text column (96): the 16 DIP after the box's right edge is the same gap a
  list row leaves between its checkbox and its next column.
- **The autostart combo's corner radius matches the language picker** (`kRadius`, 6; it
  was hard-coded to 4).
- **The sticky group header shows the window's Mica backdrop instead of an opaque fill.**
  The band is no longer filled with `theme.windowBg`; the rows are clipped below
  `pin.top + kHeaderHeight` in `DrawList`, so nothing scrolls visibly underneath it.
  Offscreen renders look the same because `RenderToPng` fills its bitmap with
  `theme.windowBg`.

- **The filter flyout's radios follow the WinUI RadioButton look.** A 20 DIP circle with a
  1 DIP `ControlStrongStroke` ring and a subtle `ControlAltFill` disc when unselected; when
  selected the whole disc is accent-filled with a `TextOnAccent` dot (12 DIP at rest, 14
  DIP under the pointer). The old look (2 DIP accent ring + accent dot) was not Fluent.
- **Keyboard toggles under the 已隐藏 filter leave the focus where the row was.** Space /
  Enter on a focused row that jumps to another group now puts the focus on the shortcut
  that was directly below it in the old order (on the one above when it was the last row
  of the whole list), and the single selection follows it so the next Space acts on that
  neighbour. It is one rule (`FocusAfterHiddenMove`), not a spot fix per call site;
  `AnnounceFocus` raises the normal focus-changed event so Narrator reads the neighbour
  with its group label after the name. Other filters, where a toggle does not move rows, are unchanged
  (focus stays on the same shortcut). Also: when the group action button disappears after
  「全部取消隐藏」, `RebuildDisplay` now demotes the keyboard focus back to the list
  (`DemoteHiddenFocus`) instead of leaving it on a control that is gone.

- **The footer drops the “· hidden elsewhere” tail when there is nothing to report.** With
  `externalHiddenCount == 0` the summary uses the new two-part string
  (`status.summaryNoExternal`, e.g. "共 12 个快捷方式 · 本工具隐藏 0 个"), so the dangling
  middle dot is gone. Any externally hidden shortcut brings the old three-part sentence
  back. Strings in 11 languages.

- **The search box asks for the text I-beam cursor.** `WM_SETCURSOR` sets `IDC_IBEAM`
  only while the pointer is inside `layout.search`; a drag that began in the box
  (`selecting_`) keeps it while the pointer wanders. Everywhere else the message falls
  through to `DefWindowProc` and the class arrow stays — no other region changes its
  cursor.

### Fixed

- **Edge-case mouse/keyboard guards after the 0.2.0 additions.** A second press that
  arrives as `WM_LBUTTONDBLCLK` skipped the About-card / filter-flyout / toast /
  scrollbar guards and could toggle a row behind them. The filter flyout also let the
  wheel and right-click through to the list. `WM_MOUSELEAVE` now resets the tracking
  flag (hover states no longer stick after the first leave), and the system-menu popup
  does the same foreground handshake as the other menus.
- **Selection edge cases.** With several rows selected, Space in 已隐藏 could move the
  focus to a selected shortcut that had just moved to the hidden group; the successor
  is now the nearest unselected row. A search that filters out the focused shortcut now
  clears the focus row instead of leaving it on the unrelated row at that index. A
  filter whose save fails no longer announces success.

- **The tray tooltip is asserted after the v4 switch.** `NIF_SHOWTIP` is a v4 flag and
  putting it only in the `NIM_SETVERSION` call turned out not to be reliable: after
  some starts the icon had no hover text. Now, once the version call succeeds, the
  tooltip is re-asserted with a `NIM_MODIFY` carrying `NIF_TIP | NIF_SHOWTIP` (the
  shell treats that flag as sticky and a later MODIFY without it drops the tooltip).

- **Right-clicking the caption band opens the Windows window menu.** A real right-click
  on the band arrives as `WM_NCRBUTTONUP` with `HTCAPTION`; it fell through to
  DefWindowProc, which showed nothing (its popup fails while PowerToys' Always On Top
  is running). That message now calls `ShowSystemMenu`: the `GetSystemMenu` items are
  cloned with `GetMenuItemInfoW` + `InsertMenuItemW` — localized text with its `&`
  mnemonics, `fType` / `fState` (restore / move / size follow the window state),
  command id and `hbmpItem` (the stock `HBMMENU_POPUP_*` restore / minimize / maximize /
  close icons) — and the chosen id is posted as `WM_SYSCOMMAND`. The items are copied
  into our own popup because `TrackPopupMenu` on the system-menu handle itself
  fails with `ERROR_INVALID_MENU_HANDLE` (1401) in that state. `WM_CONTEXTMENU` with a
  point in the band (the synthesised path) goes the same way.

- **The filter flyout fits its labels.** Its width was a fixed 236 DIP, which clipped
  the longer translations. It now measures the title and the four labels with the fonts
  they are drawn with (at least 236 DIP, capped to the window width); Italian grows to
  253.6 DIP for "Programmi di disinstallazione". `ComputeFilterMenu` is no longer const.

- **The toolbar divider follows the layout again.** `DrawHeader` drew its horizontal
  rule at a literal y = 132 (old toolbar bottom 116 + 16), which the caption band had
  left behind above the toolbar. It is now `layout.search.bottom + 16` and sits below
  the toolbar like everything else. (Audit of the remaining vertical positions: they
  all come from the Layout rects or `kTitleBandHeight` — `ClampScroll` and
  `ComputeLayout` both add the band to the 136 list top.)

- **UI Automation tree navigation only ever exposed the first control.** In `Navigate`
  the `else if` after `for (...) if (exists(i)) target = i;` bound to the inner `if` (a
  dangling `else`), so `NextSibling` / `PreviousSibling` never ran for root children:
  walking the tree from a UIA client stopped at Search (1 of 9 children). Braces were
  added; the tree now lists every control including the new footer check box. Found
  while checking that the check box is reachable.


- **The footer names the single selected row, not the focus.** After a `Ctrl`+click took a row out of the
  selection the footer showed that just-clicked (focused) row's path, although another row was
  the one selected. With exactly one row selected the footer now reads that row's path.

- **Icons no longer stall behind everything you scrolled past.** The icon queue was
  first-come-first-served and served by one worker: a fast scroll enqueued every row that
  passed by, so the rows actually on screen waited for all of them — and a single slow
  `SHGetFileInfo` (a cold icon cache; one shortcut here took 10.4 s) held up everything
  behind it. Now each frame moves the icons it is showing to the front of the queue, in
  screen order, and three workers share the queue instead of one. In a test where one icon
  was made to sleep 8 s, the 1-worker build completed the bottom-visible icons only after
  the sleep (they finished 0–31 ms after it); the 3-worker build completed them about 0.5 s
  after the slow icon started.

- **The tray menu follows a light/dark switch made after logon.** The watcher is a
  long-running process; `SetPreferredAppMode(AllowDark)` did not pick up a later system
  theme change, so its menu stayed in the theme it had when it started. `ApplyNativeDarkMode`
  now passes `ForceDark`/`ForceLight` — the mode computed from `AppsUseLightTheme`, the same
  value the window uses — and the already-running watcher follows: measured 249 → 44 → 249
  over light, dark, light, with the window's own context menu doing the same (232 → 59 → 232).

- **The tray icon shows its hover text again.** `NOTIFYICON_VERSION_4` suppresses the
  standard tooltip unless `NIF_SHOWTIP` is set in the `NIM_SETVERSION` call, and it was
  not: the tooltip string had been filled in since the beginning, but the shell never
  displayed it. `AddIcon` now sets the flag alongside the version.

## [0.1.1] - 2026-11-09

### Fixed

- **The footer names the single selected row, not the focus.** After a `Ctrl`+click took a row out of the
  selection the footer showed that just-clicked (focused) row's path, although another row was
  the one selected. With exactly one row selected the footer now reads that row's path.

- **Clicking a row after scrolling no longer jumps the list to the top.** Every click that
  was not on the search box went through `SetFocusTarget(List)`, whose "no row yet" branch
  invented row 0 and scrolled it into view. With no row focused — the normal state after
  the wheel or a scrollbar drag — the first click therefore moved the view before the hit
  test ran, and toggled whatever row ended up under the pointer. That branch now runs only
  for keyboard entry (Tab, and Down from the search field), which is where revealing the
  focused row belongs. Measured with two builds scrolling five notches and clicking: the
  old one toggled `Shortcut 02`, the fixed one toggled `Shortcut 14`, the row actually
  under the pointer.

- **Setup no longer offers to leave the running app alone.** Inno's Restart Manager
  dialog has a "do not close the applications" button, and choosing it let Setup copy over
  a locked executable and fail at that point. `CloseApplications=no` turns that dialog off;
  `PrepareToInstall` asks the watcher to leave, closes the open window politely, and only
  prompts before a forced close — answering *no* now cancels the installation rather than
  carrying on.

- **Upgrading while the watcher runs no longer leaves a zombie process.** Windows cannot
  replace a running executable, so Setup asks Restart Manager to close the app; the tray
  window answered `WM_CLOSE` with `DefWindowProc`, which destroyed the window without
  ending the process. The survivor kept the `Local\NoUninstallIcon.Background` mutex, so
  the icon was gone, hiding continued invisibly, and no new watcher could start
  (`ERROR_ALREADY_EXISTS`) — even "launch after install" could not bring one back. The
  tray window now ignores `WM_CLOSE` outright, and leaves only when asked properly.

### Added

- `--stop-watcher`: asks a running watcher to leave without touching `state.dat`. The
  request travels through the shared section a mode change already uses, so it reaches
  watchers built before the switch existed, and the stored mode survives unchanged.

### Changed

- The installer stops a running instance before it copies anything: `--stop-watcher`
  when the installed build supports it, then `WM_CLOSE` to the window, then — only if
  something is still alive — a prompt before forcing it closed. Declining cancels the
  installation. Silent installs force it closed without asking, because there is nobody to
  ask.

### Notes

- The forced close is a fallback for 0.1.0, whose watcher knows no other way out. From
  0.1.1 onwards the stop is always the graceful kind, and the stored mode is untouched.

## [0.1.0] - 2026-11-03

First release.

### Added

- **The list.** Every `.lnk` and `.url` under the per-user and all-users Start menu,
  split into *Uninstall entries* and *Other shortcuts*, sorted with the user's own
  collation (`CompareStringEx` with digits-as-numbers, so Chinese sorts by pinyin and
  `App 2` comes before `App 10`).
- **Hiding that can be undone.** A shortcut is hidden by setting `FILE_ATTRIBUTE_HIDDEN`
  on the file. Each record keeps the attributes the file had *before*, so unchecking
  restores what was there instead of blindly clearing the bit: a shortcut that was
  already hidden by something else stays hidden when this program lets go of it, and is
  shown as "hidden elsewhere" rather than claimed.
- **Immediate apply with undo.** No OK button: a toggle takes effect at once, with a
  toast that offers Undo.
- **Group and bulk actions.** Hide all / Unhide all per group, Unhide everything, rescan,
  and search over names and paths.
- **Optional sign-in apply** through a Task Scheduler task that needs no UAC prompt at
  logon. Four modes: Off, once per sign-in, keep watching (tray icon), and watch without
  a tray icon. The window can be closed and the watching continues.
- **Two processes, deliberately.** The window, which elevates once and is heavy because
  it draws everything, and a small watcher that owns the tray icon and the attribute
  writes. Measured at roughly 82 MB and 2.5 MB of private memory respectively.
- **Eleven languages** — English, Simplified and Traditional Chinese, Japanese, German,
  French, Spanish, Russian, Korean, Brazilian Portuguese, Italian — following the system
  language by default, switchable at runtime without a restart.
- **Light and dark themes** that follow the system, including the system's own dark
  popup menus, with the Mica backdrop where Windows offers it.
- **An interface drawn by hand** with Direct2D, DirectWrite and DirectComposition: no
  child windows, no third-party libraries, a UI Automation tree for screen readers.
- **An installer** that follows the system theme, offers all eleven languages, shows the
  product name in the chosen language, and removes the uninstall shortcut that an older
  build left in the Start menu.
- **A portable archive** that keeps everything beside the executable, with a `Reset.cmd`
  that undoes the program's effect without deleting it.
- **Command line**: `--apply`, `--background`, `--restore`, `--cleanup`, `--dump`,
  `--selftest`, `--screenshot`, `--capture`, `--log`, and a few test-only switches.

### Notes

- The binaries are **unsigned on purpose**. A self-signed certificate would carry an
  untrusted publisher name, which is no better than none, so releases stay unsigned and
  Windows will show the usual warning.
- Logging is **off by default**; `--log` or `NOUI_LOG=1` turns it on.
- Requires 64-bit Windows 10 (1809 or newer) or Windows 11.

### Known limitations

- **Pinned Start tiles are not affected.** They are stored separately from the All-apps
  list, so hiding a shortcut does not unpin anything.
- **Packaged (Store/UWP) apps have no shortcut file** and cannot be hidden this way.
- With Explorer's *show hidden files* enabled, a hidden shortcut may still appear.
- The data directory is locked against other sessions, not against other machines: keep
  it on a local disk.
