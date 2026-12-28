# Win32 notes

The details that took the longest to get right, and why the code looks the way it does.
Everything here is something that failed at least once during development.

## The window

- A single top-level `WS_OVERLAPPEDWINDOW` window (`WS_CAPTION` kept; see *The caption
  band* below) with `WS_EX_NOREDIRECTIONBITMAP`. There are no child HWNDs: the list,
  search box, buttons, dropdowns and dialogs are all drawn by hand and hit-tested by
  rectangle.
- Rendering is D3D11 → DXGI swap chain → Direct2D device context, composed with
  DirectComposition (`DCompositionCreateDevice`, `CreateTargetForHwnd`).
- Mica is requested through `DwmSetWindowAttribute`; when the system refuses it the
  window simply paints its own background. Nothing in the layout depends on it.
- The process is `PerMonitorV2` DPI aware. `WM_DPICHANGED` recomputes the scale factor;
  all layout is in DIPs and multiplied by `scale_` only at the edge.
- Text is DirectWrite. Caret position, selection and hit testing in the search box are
  computed from the text layout, not from character counts, so proportional and complex
  scripts behave.
- IME: `WM_IME_STARTCOMPOSITION` / `COMPOSITION` / `ENDCOMPOSITION` are handled and the
  composition string is drawn at the caret. `WM_IME_CHAR` is swallowed, because the
  result already arrives through the composition message.

## The caption band

The window has no visible title strip: the system caption area belongs to the client and
our own header starts at the very top. The frame, the rounded corners, Mica and — this
is the point — the real system minimize / maximize / close buttons stay.

**The trick is that `WS_CAPTION` is never removed.** `WM_NCCALCSIZE` only gives the
client more room; DWM keeps drawing the caption buttons it would normally draw and keeps
reporting them in `DWMWA_CAPTION_BUTTON_BOUNDS`. The usual custom-frame recipe (drop
`WS_CAPTION` too) does lose the buttons on Windows 10/11. The supported way to keep them
is the Windows App SDK's AppWindowTitleBar, which was not wanted as a dependency.

**The geometry.** For a normal window the client is the window rect minus the invisible
resize border on the left / right / bottom (`SM_CXSIZEFRAME + SM_CXPADDEDBORDER`: 9 px at
120 dpi), with the top still at the window top. That border has to stay non-client: DWM
lays the caption buttons out against the *visible* frame. With the client covering the
whole window rect the buttons ended one border-width short of the right edge — visible
as a gap beside the close button's hover fill. When maximized the same left / right /
bottom inset applies, but the top stays at the window-rect top: the 9 px overhang above
the work area stays in the client. Pulling that top in (client = the work area) leaves
a non-client strip along the top, and then `DwmDefWindowProc` declines the
caption-button hit test — the buttons show their tooltip but no hover animation. So
normal and maximized are the same formula except for the top.

The top `kTitleBandHeight` (32 DIP) of the client is the blank band that replaces the
caption. Mica shows through it, the DWM buttons sit in its top-right, and
`ComputeLayout` puts the title, toolbar, list etc. below it (`ClampScroll` adds the same
height). After the shift a divider in `DrawHeader` was still a literal y = 132 and sat
above the toolbar for a while; it is now `layout.search.bottom + 16`.

**Hit testing.** With the client covering the caption, `DefWindowProc` no longer
hit-tests the frame, so `WM_NCHITTEST` does it: the caption button cluster comes from
`DWMWA_CAPTION_BUTTON_BOUNDS`, split in thirds → `HTMINBUTTON` / `HTMAXBUTTON` /
`HTCLOSE`; the rest of the band → `HTCAPTION` (drag, double-click, edge snap, system
menu); the outer border → the resize codes (not while maximized); everything else falls
through to `HTCLIENT`. The band check is in client coordinates — when maximized the
client origin is not the window origin.

**`DwmDefWindowProc` gets first claim on every message.** That is what runs the caption
buttons' hover / press animation and the Windows 11 Snap Layouts flyout. Without it the
message fell straight to our own hit test: the buttons lit up only while pressed, and
maximizing lost the hover entirely. Calling it for `WM_NCHITTEST` alone is not enough
(it declines that one) — the caption-button state is driven from the other messages it
sees.

**Starting maximized** needs nothing special: `WM_NCCALCSIZE` has no zoomed branch (one
formula for both states); the only `IsZoomed` check is the live resize-border guard in
`WM_NCHITTEST`. Checked with `Start-Process -WindowStyle Maximized`: `IsZoomed` true,
window 1938×1038 at (−9,−9), client 1920×1029, hit codes 8/9/20.

### The system menu

`WM_NCRBUTTONUP` with `HTCAPTION` is the real right-click on the band (not
`WM_CONTEXTMENU` — `DefWindowProc` did not produce one here). It used to fall through
to DefWindowProc, which showed nothing. `HandleMessage` now handles it directly:
`ShowSystemMenu` at the lparam point. A `WM_CONTEXTMENU` whose point is in the band
(the synthesised / touch path) takes the same branch. Alt+Space goes through the
native SC_KEYMENU path untouched.

`ShowSystemMenu` does **not** use the `GetSystemMenu` HMENU directly: while PowerToys'
Always On Top is running, `TrackPopupMenu` on it fails with
`ERROR_INVALID_MENU_HANDLE` (1401) (a known PowerToys bug, reproduced here). It clones
the items into its own popup with `GetMenuItemInfoW` + `InsertMenuItemW`: the
localized text with its `&` mnemonics, `fType` / `fState`, the command id and
`hbmpItem` — the stock `HBMMENU_POPUP_*` icons for restore / minimize / maximize /
close (`AppendMenuW` only carried the text). The chosen id is posted as `WM_SYSCOMMAND`.

Checked with a real right-click: the menu appears at the cursor, icons are drawn,
还原 is grayed while the window is normal, and pressing the `X` mnemonic runs 最大化.

Not defended: shell extensions that inject submenu / owner-draw items into the system
menu; Windows 10 and high contrast were not tried.

## Popup menus and dark mode

The five popup menus — the row context menu, the search box menu, the language list, the
autostart list (four in the window process) and the tray menu (in the watcher) — are plain
Win32 popup menus created with `CreatePopupMenu` and shown with `TrackPopupMenu`. They are drawn by the **theme engine**,
not by Direct2D, and `DWMWA_USE_IMMERSIVE_DARK_MODE` only affects the window frame. Out of
the box they would stay light in dark mode.

`ApplyNativeDarkMode(window, dark)` in `util.cpp` fixes that with the three uxtheme entry
points that the shell itself uses:

| Entry point | How it is reached | What it does |
|---|---|---|
| `SetPreferredAppMode(ForceDark \| ForceLight)` | ordinal **135** | forces the theme engine to the mode this program computed from `AppsUseLightTheme` |
| `AllowDarkModeForWindow(hwnd, dark)` | ordinal **133** | opts one window in |
| `FlushMenuThemes()` | ordinal **136** | drops the cached menu theme so the next menu is drawn in the new mode |
| `SetWindowTheme(hwnd, L"DarkMode_Explorer", nullptr)` | documented function, undocumented theme name | switches that window's theme |

They are unnamed exports, so they can only be resolved by ordinal — which is why the
code degrades instead of failing: if `uxtheme.dll` does not export them, the pointers stay
null and the menus keep their light appearance. Nothing else breaks.

One thing is checked before the uxtheme exports are resolved, and one is deliberately not checked:

- **The build number.** These entry points first appeared in Windows 10 1809 (17763).
  Earlier builds have the same ordinal slots occupied by **different functions**, and
  `GetProcAddress` returns a pointer for whatever is there, so the "is it null" test
  would not protect anything. `DarkModeMenuApiAvailable()` reads the real build through
  `RtlGetVersion` and returns false below 17763, leaving the menus light.
- **High contrast is deliberately not checked.** Nothing else in the interface honours
  high-contrast colours — the window paints from its own light/dark palette — so a
  high-contrast menu would be the only element that did. If the window ever grows
  high-contrast support, add the `SPI_GETHIGHCONTRAST` test here at the same time.

The window applies this from `ApplyTheme()`, which already runs on `WM_SETTINGCHANGE`, so
flipping the system theme at run time also changes the menus. The watcher calls it from
`tray::ShowMenu` because it has no window of its own that would run a theme pass — and it
re-reads the registry there every time.

**`ForceDark`/`ForceLight`, not `AllowDark`.** The first version used `AllowDark`, on the
reasoning that the theme engine would follow the same `AppsUseLightTheme` the window reads.
That works for a process that starts after the theme changes, but a watcher that has been
running since sign-in kept a light tray menu after Windows was switched to dark: the mode
was re-applied before every menu and the theme engine still drew it light (measured: menu
centre 249,249,249 before and after the switch, while the same calls in a fresh probe
process followed). `ForceDark`/`ForceLight` at the same point made the already-running
process follow — 249 → 44 → 249 over light, dark, light — and the window's own context
menu did too (232 → 59 → 232). During the investigation `AllowDarkModeForWindow` also
returned false (failure) once right after the switch; `Force` does not depend on that
call succeeding first.

## Hit testing, since there are no child windows

Every control is a rectangle computed by `ComputeLayout()`. The order of the tests in
`OnLeftDown` is load-bearing:

1. the About overlay, when open — it swallows everything;
2. the toast, including its *Undo* button — a click on the toast must not reach the list;
3. the search box and the toolbar controls;
4. the scrollbar, **before** the rows, because `RowAtPoint` ignores x — testing rows first
   meant that dragging the thumb over a row toggled that row;
5. group headers, which are overlays: a click anywhere in one is consumed;
6. rows.

The group header is *sticky*: once it scrolls past the top of the list it is painted at
a fixed position. That painted band is not where the header's content position says it
is, so the hit test has to compute the same band, and `EnsureVisible` has to leave the
same band clear or the focused row ends up half behind it.

The band has no fill: it lets the window's Mica backdrop show through. To keep a row from
showing under it, `DrawList` pushes a clip at the band's bottom (`rowsTop`) around the
row loop before drawing the pinned header. This relies on the window's swap chain being
transparent and `DWMSBT_MAINWINDOW` (Mica); offscreen screenshots still look the same
because `RenderToPng` fills its bitmap with `theme.windowBg`.

### The edit cursor

`WM_SETCURSOR` and the hit tests share one decision function,
`MainWindow::RefreshCursor`. For `HTCLIENT` the window calls it with
`fromSetCursor=true` and returns `TRUE`, so the class cursor never gets a second vote.
Non-client hits still fall through to `DefWindowProc` for the DWM caption buttons and
the resize borders. The decision order is:

1. `aboutOpen_` or `filterMenuOpen_` → arrow. Both overlays are modal for the mouse, so
   nothing behind them may advertise editing.
2. `selecting_` → I-beam. A drag that began in the search field keeps the beam while its
   mouse capture is active.
3. The pointer is inside `layout.search` and outside the clear area → I-beam.
4. Otherwise → arrow.

The clear area is the last `kSearchClearHitWidth` (30 DIP) of `layout.search` while
`query_` is non-empty. That is the same `query_` / x comparison as `OnLeftDown`, so the
cursor cannot invite a click to select text over the button that actually clears it.
Once the X has cleared the query, rule 3 gives that same right-hand spot the I-beam
again. The pointer is converted from screen to client coordinates and divided by
`scale_`, so the rule is in DIPs at every DPI.

`RefreshCursor` is also called after `UpdateQuery`, when the filter flyout or About card
opens or closes, at the end of `OnLeftUp`, and on `WM_CAPTURECHANGED`. This makes a
stationary pointer react to the new state without waiting for another mouse move (for
example, clicking the X removes it and the beam appears immediately). Direct calls are
skipped unless the window is foreground or holds capture; only `WM_SETCURSOR` is allowed
to answer while inactive. Without that guard, a background query update could replace the
cursor another application is showing.

None of this is visible to an offscreen screenshot. `tools\test-ui-cursor.ps1` covers the
field, clear button, query changes, filter flyout and About card with a real preview
window and `GetCursorInfo`; see [testing.md](testing.md#cursor-regression).

## The tray icon

The single most error-prone part of the program. What matters:

- The icon window is a **real, never-shown top-level window**
  (`WS_POPUP | WS_EX_TOOLWINDOW`). A message-only window looks like the obvious choice
  and does not work: the shell cannot deliver clicks to it.
- `NOTIFYICONDATAW` uses `uID = 1` and `uCallbackMessage = WM_APP + 10`, which is above
  `WM_USER` and therefore needs `ChangeWindowMessageFilterEx` to pass the integrity
  boundary when the watcher runs elevated. The legacy `ChangeWindowMessageFilter` is
  called too, for older shells.
- After every `NIM_ADD` the icon switches to **`NOTIFYICON_VERSION_4`**. That single
  call changes the protocol: in version 4 a right click arrives as **`WM_CONTEXTMENU`
  in the low word of the callback's `lParam`**, with the anchor point packed into
  `wParam`. Code that watches only `WM_RBUTTONUP` never sees the click at all, and that
  is exactly the bug that kept the menu from opening.
- The shell reports both `WM_RBUTTONUP` and `WM_CONTEXTMENU` for one physical click, so
  the menu is opened on `WM_CONTEXTMENU` when version 4 was accepted and on
  `WM_RBUTTONUP` otherwise. Opening it on both nested the menu into itself.
- `TaskbarCreated` is the shell telling every listener that Explorer restarted and the
  icon is gone. Re-adding unconditionally would also bring back an icon that Silent mode
  must not show, so the handler checks the desired visibility first.
- After `TrackPopupMenu` the window posts itself `WM_NULL`: without it the menu can leave
  the window in a state where the next click is not delivered.

## Integrity levels

The window relaunches itself elevated once, and the sign-in task starts the watcher at
the highest available level. That creates two classes of problem:

**Messages from a lower-integrity process do not reach a higher one.** The shell runs at
medium; the watcher's tray window runs high. `ChangeWindowMessageFilterEx` is the
sanctioned way to allow specific messages through. The same rule means a medium-integrity
`--cleanup` cannot post `WM_CLOSE` to an elevated window — the code reports that case
rather than pretending it closed the window.

**Named objects are not shared across integrity levels by default.** A section or event
created by an elevated process may be unopenable by a medium one. The session objects are
created with an explicit descriptor and a low mandatory label so that both sides can
attach; without it the uninstaller's "Off" publish failed silently.

## Accessibility

A UI Automation provider is implemented by hand (`src/a11y.cpp`): a fragment root, a
small tree of elements, `IRawElementProviderSimple` / `IInvokeProvider`-style behaviour
for the buttons, and focus events. The list publishes one element per visible row plus
the containers. Announcements for state changes go through `Notify` and are what a
screen reader hears after a hide or unhide.

Known gaps: the search field exposes no `ValuePattern`, so a screen reader cannot read
its contents; the toast is not in the tree at all.

## The scheduled task

Registered through the Task Scheduler COM API, not `schtasks`.

| Setting | Value | Why |
|---|---|---|
| principal | current user, `TASK_LOGON_INTERACTIVE_TOKEN` | the process must run in the user's session to own a tray icon |
| run level | `TASK_RUNLEVEL_HIGHEST` | the all-users Start menu needs elevation |
| trigger | logon, 20 s delay | Explorer may not be up yet, and the icon needs the shell |
| execution time limit | `PT0S` (unlimited) for watchers, `PT10M` for `--apply` | the default three-day limit silently kills a resident watcher |
| multiple instances | `TASK_INSTANCES_IGNORE_NEW` | one watcher |
| battery | do not stop on battery, do not require AC | a resident tool should not depend on the power state |
| start when available | yes | a missed logon trigger still runs |

Because the principal is an interactive token with the highest run level, the task
starts elevated **without a UAC prompt**. The consent happened when the task was
registered, which itself requires administrator rights.

## Elevation of the window

`ShellExecuteEx` with the `runas` verb, once, at start-up. The manifest is
`asInvoker` — the elevation is explicit, not a manifest requirement, so command-line
modes can run without a prompt. `NOUI_NO_ELEVATE=1` in the environment skips the
relaunch; it exists for testing and is not documented as a user feature.

When the relaunch happens, the original command line is not reconstructed: only
`--log` is forwarded. `--about` and `--theme` are therefore lost on an elevated start.
That is a known limitation, not an accident of the current code.
