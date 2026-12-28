# Rendering and the list

How the window is drawn, why it is drawn by hand, and how the list stays cheap with a few
hundred entries.

This is the layer below [architecture.md](architecture.md): that document explains what
the program does, this one explains how a frame reaches the screen.

## Layers

```
input  →  MainWindow (layout, hit testing, state)
       →  Draw(): header, toolbar, list, footer, focus ring, toast, About
       →  Painter (filled rects, text, lines, clipping) on an ID2D1RenderTarget
       →  ID2D1DeviceContext  (the window's swap chain, or an off-screen target)
       →  ID3D11Device        (BGRA support; hardware, WARP as a fallback)
       →  DXGI flip-sequential swap chain for composition
       →  DirectComposition visual attached to the window
       →  DWM composites it over the Mica backdrop
```

There are no child HWNDs anywhere. Every control — checkbox, search box, dropdown,
scrollbar, toast, About card — is a rectangle computed by `ComputeLayout()` and drawn by
hand. That is what makes the window able to be one translucent Mica surface instead of a
grid of grey child windows, and it is also why all the hit testing is explicit.

## The device stack

| Layer | Detail |
|---|---|
| D3D11 | `D3D11_CREATE_DEVICE_BGRA_SUPPORT`, feature level 11.1 then 11.0 then 10.1; if hardware creation fails the device is created on WARP, so the window still works in a VM or with a broken driver |
| Swap chain | `CreateSwapChainForComposition`, `DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL`, two buffers, `B8G8R8A8_UNORM`, **premultiplied alpha** |
| D2D | `ID2D1DeviceContext` on the swap chain's back buffer; `D2D1_UNIT_MODE_DIPS`; per-primitive antialiasing; **grayscale** text antialiasing, because ClearType cannot be composited onto a translucent surface |
| DComp | The swap chain is set as a visual's content, and the visual is the root of a composition target created for the window |

`GfxBegin` clears to **transparent**, not to a background colour: what shows through is
whatever DWM put behind the window — the Mica backdrop when the system supports it, and
the desktop otherwise. Where a region must be opaque (the About card, the toast) the
drawing code fills it with an opaque colour. The sticky group header has no fill: the
band shows the same backdrop as the rest of the window, and `DrawList` clips the rows
below the band (they used to be painted under an opaque fill). Offscreen renders still
look the same because `RenderToPng` clears the bitmap with `theme.windowBg`.

`GfxResize` releases the D2D target bitmap, calls `ResizeBuffers`, and creates a new
target from the new back buffer. Forgetting to release the old target before resizing is
the classic way to make `ResizeBuffers` fail with `DXGI_ERROR_INVALID_CALL`.

`Present(1, 0)` is used, so the frame is paced by the monitor rather than being queued.

## Mica

Three DWM attributes are set when the window is created:

| Attribute | Value |
|---|---|
| `DWMWA_USE_IMMERSIVE_DARK_MODE` | follows the system light/dark setting |
| `DWMWA_WINDOW_CORNER_PREFERENCE` | rounded corners |
| `DWMWA_SYSTEMBACKDROP_TYPE` | `DWMSBT_MAINWINDOW` — the Mica material |

All three are best effort: on Windows 10 the calls fail and the window draws on whatever
the desktop shows through the transparent clear. Nothing in the layout depends on Mica.

## The caption band

The window keeps `WS_CAPTION` — that is what keeps DWM drawing the real minimize /
maximize / close buttons — but `WM_NCCALCSIZE` takes the caption strip away: for a
normal window the client is the window rect minus the invisible resize border on the
left / right / bottom (`SM_CXSIZEFRAME + SM_CXPADDEDBORDER`); the top stays at the
window top. Keeping that border non-client is what makes the caption buttons end flush
with the window's visible right edge — a client that covered the whole window rect had
a 9 px strip to the right of the close button's hover fill. The top `kTitleBandHeight`
(32 DIP) of the client is the blank band that replaces the caption: Mica shows through,
the DWM buttons sit in its top-right, and `ComputeLayout` starts everything else
(title, toolbar, list) below it. `ClampScroll` adds the same height.

`WM_NCHITTEST` restores what the default frame would have hit-tested: the caption
button cluster comes from `DWMWA_CAPTION_BUTTON_BOUNDS` (thirds → `HTMINBUTTON`,
`HTMAXBUTTON`, `HTCLOSE`), the rest of the band is `HTCAPTION` (drag, double-click,
system menu), the outer edge (not while maximized) gives the resize codes, the rest
falls through to `HTCLIENT`. The inset is the same when maximized: left / right /
bottom lose the invisible resize border, while the client top stays at the window rect
top — a maximized window rect overhangs the work area by that border there. Pulling the
top in to the work area leaves a non-client strip along the top, and `DwmDefWindowProc`
then declines the caption-button hit test — the buttons show their tooltip but no
hover animation. Without the inset the maximized content ran right up against the
screen edges (a 1938 px client instead of 1920 at 125%).

`HandleMessage` calls `DwmDefWindowProc` first on every message. In the normal state it
handles the caption-button hit test itself (returning the HT code), and that is what
runs the hover animation and the Snap Layouts flyout; our `WM_NCHITTEST` covers the
rest of the band and the edges, and is the fallback wherever DWM declines.

Right-clicking the band: a real right-click arrives as `WM_NCRBUTTONUP` with
`HTCAPTION` (the code our `WM_NCHITTEST` gives the band) — DefWindowProc's default
showed nothing here. `HandleMessage` handles that message directly and calls
`ShowSystemMenu` at the lparam point; `WM_CONTEXTMENU` with a point in the band (the
synthesised path) takes the same branch. `ShowSystemMenu` clones the `GetSystemMenu`
items with `GetMenuItemInfoW` + `InsertMenuItemW`: localized text with its `&` mnemonic,
`fType` / `fState`, command id and `hbmpItem` (the stock `HBMMENU_POPUP_*` icons for
restore / minimize / maximize / close; `AppendMenuW` only carried the text). The clone
is shown with `TrackPopupMenu`; the raw system-menu handle fails with
`ERROR_INVALID_MENU_HANDLE` (1401) while PowerToys' Always On Top is running. The
chosen id is posted as `WM_SYSCOMMAND`. Checked: the icons are drawn, 还原 is grayed
when the window is not maximized (fState from the system item), and pressing the
mnemonic `X` runs 最大化.

## The painter

`Painter` is a thin wrapper over an `ID2D1RenderTarget`:

- **Text formats are cached** by family, size (in tenths of a DIP) and weight. The cache
  is a `std::map`, and `Format()` returns a borrowed pointer owned by the painter.
- **Brushes are cached** by packed RGBA. Every `FillRect`, `Line`, `Circle` and `Text`
  call takes a colour, not a brush; the painter finds or creates the brush.
- `Hairline()` returns `1 / scale`, so a "one pixel" line really is one pixel at any DPI.
- **Clipping is a stack**: `PushClip` / `PopClip` must be balanced to zero. The list
  pushes the list rectangle, draws, and pops.
- Fonts: `Segoe UI Variable Text` for body, `Segoe UI Variable Display` for the title,
  `Segoe Fluent Icons` for glyphs (search, clear, refresh, check, globe, info). The
  system font fallback is attached to every text format, so a language the font lacks
  still renders.

## Layout

All geometry is in DIPs (`1/96 inch`); the only place `scale_` appears is at the edge,
when a rectangle is converted to pixels or to a point. The constants that define the
window:

| Constant | Value | What it is |
|---|---|---|
| `kRowHeight` | 48 | one shortcut row |
| `kHeaderHeight` | 34 | a group header, pinned or not |
| — | 10 | the gap between groups |
| `kToolbarTop` / `kToolbarHeight` | 80 / 36 | the search row |
| `kFooterHeight` | 46 | the status bar |
| `kCheckLeft` / `kCheckSize` | 28 / 20 | the checkbox |
| `kIconLeft` / `kTextLeft` | 64 / 96 | the icon and the text column |
| minimum window | 820 × 560 DIPs | enforced in `WM_GETMINMAXINFO` |

`ComputeLayout()` is called at the start of drawing and at the start of hit testing, so
both always agree on where a control is.

### The toast

`ShowToast(text, undoable, severity)` shows the action feedback above the footer for six
seconds. It is drawn the way a WinUI InfoBar would be: a neutral card (`dialogBg`) with
a 1 DIP `dialogStroke` border, radius 8, the filter flyout's soft shadow, 48 DIP tall;
a 20 DIP severity disc (`success` / `critical` / `accent`) with the glyph WinUI's
InfoBar uses for it: Segoe Fluent Icons F13E (check), F13D (error ✕) and F13F
(plain i), at 22 DIP — the InfoBar glyphs are small for their em box (16 DIP gave a
~7x5 px ink in the 20 DIP disc). Their ink sits 1 DIP left of the em-box centre, so the
text rect is nudged 1 DIP right to centre it, then 0.5 DIP left and 0.35 DIP up:
geometrically centred, the ink still read slightly low-right. The E946 Info and E783 ErrorBadge glyphs draw their own
ring, which doubles the disc; the InfoBar glyphs are the ring-less ones meant for the
filled disc. Text is 13 DIP primary. Undo is an accent link-like
button whose width is measured from `toast.undo` in `RefreshText` (`toastUndoWidth_`)
and gets a hover fill; a 32 DIP ✕ (`toastClose`) dismisses. `toastHot_` (0 none,
1 undo, 2 close) is set from `OnMouseMove` and cleared on `WM_MOUSELEAVE`, on dismiss
and when the timer hides the toast. The timer, the click-through blocking and the undo
callback are the same as in the old dark snackbar.

## The display list

The list is not built from the model on every frame. `RebuildDisplay()` converts
`model_->rows` into a flat `entries_` vector:

```
Entry { bool header; int value; float top; float height; }
```

`value` is the group number for a header, or the **row index** for a row. `top` is the
absolute offset in DIPs from the top of the content, and `height` is 34 or 48. A header
is inserted whenever the group changes, plus a 10 DIP gap between groups. The total is
cached as `contentHeightCache_`, which is what the scrollbar and every clamp use.

`RebuildDisplay` runs when the model changes — after a scan finishes, after a filter
keystroke, after a row is hidden — not per frame.

## Drawing the list

`DrawList` walks `entries_` in order and stops early:

```cpp
for (const Entry& entry : entries_) {
    float top = layout.list.top + entry.top - scroll_;
    if (top + entry.height < layout.list.top) continue;   // above the view
    if (top > layout.list.bottom) break;                  // below the view: done
    ...
}
```

So the cost is proportional to the visible rows, not to the number of shortcuts. The
skipped-prefix scan is linear, which matters not at all for a few hundred entries and is
the price of not maintaining an index from scroll offset to first visible entry.

Everything else in the list is derived from the same offsets: `RowAtPoint` (which does
not care about x), `EnsureVisible`, the page keys, and the sticky header, which is drawn
after the rows. It has no fill: the rows are clipped below its band (`rowsTop` in
`DrawList`) so the band shows the window's Mica backdrop, not a row that scrolled under
it.

The sticky band has one computation, `PinnedHeaderAt(entries, listTop, scroll)`: the header
whose entry has scrolled past the top, its index, and the top of the band — including the
part where the next group header pushes it out. Drawing, hit testing, `EnsureVisible`, the
page keys and the Hide-all button all call it (the button reads the single result too, so it
disappears when the other group's header takes over). Four separate copies of that loop is
what once let `EnsureVisible` drift out of step with what was painted. `PinnedHeaderHeightAt`
is a thin wrapper for the two callers that only want the covered height; while a header is
being pushed out that height is smaller than the full band, and the wrapper reports the
covered part.

## Icons

Shell icons are slow to obtain, so they are fetched off the UI thread:

1. The UI thread asks `IconFor(path)`; a miss puts the path on a queue and returns null.
2. `IconWorkerMain` pops the queue, calls `SHGetFileInfo` with `SHGFI_ICON`, converts the
   `HICON` to a 32-bit premultiplied BGRA `IWICBitmap`, stores it under a mutex, and posts
   `WM_APP_ICON_READY` to the window.
3. The window copies the finished bitmaps into `ID2D1Bitmap`s on the UI thread — D2D
   resources are not thread safe — and repaints.

Two things keep a fast scroll from leaving the visible rows without icons:

- **What is on screen goes first.** `IconFor` remembers each missing path the frame asked
  for (`iconWanted_`); at the end of `Draw()`, `PrioritizeVisibleIcons` moves them to the
  front of the queue in screen order. Without it the queue was plain FIFO: scrolling past
  300 rows queued all of them in order, so the row now visible waited for every row
  scrolled past. (Seen in the worker log: after a wheel storm the pre-fix build kept
  taking Item 001, 002, … while the window was already showing the bottom of the list.)
- **A pool of three workers, not one.** `SHGetFileInfo` on a shortcut can take seconds (a
  cold shell icon cache; one measurement here had a single shortcut take 10.4 s). One
  worker meant every icon behind that shortcut waited with it. With the pool, the other
  two keep going: in a test that made one icon sleep 8 s, the 1-worker build completed the
  bottom-visible icons only after the sleep, the 3-worker build completed them ~0.5 s in.

  The pool exposed a shell race. `SHGetFileInfo`'s first calls are not safe to run
  concurrently: on a fresh process, several workers starting together fail in the first
  batch, and later calls can fail too (`GetLastError` 0, 298 or 15106). A plain 250 ms
  delay still failed every time. A single serialized call before the concurrent wave is
  enough: in the fresh-process probe, all 12 unwarmed three-worker runs failed (31 failed
  calls), while one serialized warm-up followed by 30 three-worker and 15 six-worker runs
  had no failures.

  Each worker therefore passes through `std::call_once(iconWarmOnce_, ...)` before it
  touches the queue. The initializer calls `SHGetFileInfo` once for the application's own
  executable, destroys the `HICON`, and logs the result. The other workers wait in
  `call_once` until that call completes; the UI thread is never blocked. After the
  warm-up the three workers run in parallel as before. A failed extraction still goes
  back to the front of the queue for up to `kIconRetries` retries; each failure logs the
  path and attempt number. With the warm-up, the startup race no longer reaches those
  retries.

The cache is keyed by shortcut path and lives for the process. The workers are started
when the window is created and joined in `WM_DESTROY`; leaving them running past
destruction would post to a dead HWND. `--capture` destroys its window as well: posting
`WM_QUIT` directly skipped that join and let thread destruction call `std::terminate`.

Off-screen rendering (`--screenshot`) has no worker, so `IconFor` extracts the icon
inline when the painter targets an off-screen bitmap. Otherwise every screenshot would
be missing its icons.

## Text and the search box

The search text is a `std::wstring`; the caret is a character index into it. There is no
cached text layout: click-to-place and selection dragging build one for the current text
and hit-test it with `HitTestPoint`, which is exact — kerning included — and constant
time. Measuring every prefix, the obvious alternative, was O(n) layouts per mouse move.
`Home` and `End` set the index directly.

The composition string for an IME is drawn at the caret, and `WM_IME_CHAR` is ignored
because the result already arrives through `WM_IME_COMPOSITION`.

## Focus, selection and hover

Four pieces of transient state, none of them persisted:

| State | Meaning | Drawn as |
|---|---|---|
| `focusRow_` | the row the keyboard is on (after `Ctrl`+arrow it may sit outside the selection) | focus ring around the row (keyboard) |
| `selectedKeys_` | the multi-selection: a set of shortcut keys | `theme_.pressed` fill on each selected row |
| `anchorKey_` | the fixed end of a `Shift` range | – |
| `hotRow_` | the row under the pointer | subtle fill |

The selection is stored by key (the same normalised path the state file uses), never by
row index: a rescan or a search reorders the rows, so an index would point at another
shortcut the moment the list is rebuilt. `SyncSelection()` runs at the end of
`RebuildDisplay()` and drops keys that are no longer listed (and an anchor that is gone).

`focusRow_` is the focus, not the selection: `Ctrl`+arrow moves it without touching
`selectedKeys_`, and the focus ring then sits on a row that is not selected. A plain
arrow (or a click without modifiers) calls `SelectOnlyRow`, which sets the selection to
that row and makes it the anchor. `Shift`+move rebuilds the selection as the range from
the anchor to the focus; the first Shift after Esc or after Tab uses the row focus was on
before the move as the anchor. `Ctrl`+Space toggles one row's membership and makes it
the anchor; `Ctrl`+A fills the set with every listed row; `Esc` clears set, anchor and
focus.

A toggle goes through one of three paths: `ToggleRow` for a single row (checkbox click,
double click), `ToggleSelectedState` for `Space`/`Enter` over the set, and the context
menu's bulk branch. The last two call `App::HandleToggleMany` — one transaction with one
save, one toast and one undo entry; it is the same function the uninstall-group button
now uses. The menu offers only what the selection's state allows: *Hide N selected* when
all are shown, *Show N selected* when all are hidden, and for a mixed selection *Invert N
selected* on top of both. Invert goes through `App::HandleInvertMany` and the shared
`HandleToggleActions`, which takes per item `{index, hide}`; `LastAction` keeps one state
per key so undo can invert each item. The two open-location items are greyed out while
more than one row is selected.

They are independent: moving the mouse does not move the keyboard focus, and pressing a
key does not fabricate a hover. Hover is cleared on `WM_MOUSELEAVE`, and a click on a
group header (or on empty space) clears the selection and the focus rather than leaving
a row selected behind the header.

## Filters and groups

`FilterMode` (model.h) is the funnel menu choice: None (one group, 快捷方式), Hidden,
Uninstall or UserScope. `FilterGroupOf(item, filter)` / `FilterGroupCount(filter)` are the
one place that decides a group; `Model::Recompute` buckets the query-filtered items by
that, sorts each bucket by name and fills `rows` + `groupCounts`. `RebuildDisplay` reads
`Model::GroupOfRow(row)` for the header entries, `GroupLabel(group)` paints the header and
is also the group part of the row's a11y name (`a11y.rowGrouped` = name, group, state —
the shortcut's own name comes first so the reader does not wait for the group), and
`HideActionRect` / `GroupHasAction` look
only at group 0 under the Uninstall and Hidden filters. `App::HandleHideGroup` takes the
group-0 rows of the active filter. A filter change persists through
`callbacks.filterChanged` into `AppSettings::filter` (`S filter ...` in state.dat).

Because the 已隐藏 regroup happens as soon as a row is hidden or restored, `RebuildDisplay`
remembers `RowKey(focusRow_)` before `Recompute` and puts `focusRow_` back on the same
shortcut afterwards (the selection is key based already); `ApplyFilter` then resets the
scroll to the top. UIA reads the same `GroupLabel` for the row name's group part (after
the name) and `GroupActionAccessibleName()` for the action button, so what is painted and
what is spoken cannot drift. While the flyout is open the snapshot holds only a Pane "筛选" and
its four RadioButtons (the same Dialog element the About card uses), with
`filterMenuFocus_` as the focused flag and `selected` as IsSelected; `Select()` posts
`kMessageFilterSelect` to apply the filter.

Focus after a regroup: only the 已隐藏 filter moves rows when the user toggles them.
`ToggleSelectedState` captures, before the toggle, the focused key, its group and the key
of the row below it (the row above when it was the last row). `FocusAfterHiddenMove`
then checks whether that key's group changed; if so it puts `focusRow_` on the saved
neighbour, calls `SelectOnlyRow` on it (so the single selection — and therefore the next
Space — is there, not on the row that flew away) and announces the focus with
`AnnounceFocus()`. If the group did not change nothing happens. `RebuildDisplay` ends with
`DemoteHiddenFocus()`: the group action button can vanish with the rebuild (under 已隐藏
「全部取消隐藏」empties its group), so the focus must not stay on a control that is gone.

Flyout radios: 20 DIP disc, 1 DIP stroke, unselected = subtle `ControlAltFill` disc inside
`ControlStrongStroke`; selected = accent disc with a `TextOnAccent` dot, 12 DIP at rest and
14 DIP when the pointer is on the item (10 DIP pressed is not modelled — this is not a
press-and-hold control).

## Accessibility publishing

`PublishAccessibility(layout)` is called from `Draw()`, after the list has been drawn and
before the toast and the About card. That is deliberate: the tree is published from the
same rectangles that were just painted, so what a screen reader reports and what is on
screen cannot disagree. The cost is that the tree is rebuilt per frame; for a list of a
few dozen visible rows that is cheaper than keeping it in sync incrementally.

While more than one row is selected the footer tri-state check box is published too
(`Element::SelectionCheck`, `UIA_CheckBoxControlTypeId`). `SnapshotElement::toggleState`
carries Off / On / Indeterminate; the provider answers `UIA_TogglePatternId` with an
`IToggleProvider` whose `Toggle()` posts `a11y::kMessageToggleSelection` so the UI thread
runs the same `ToggleSelectionCheck` as a click. Its name is the "N selected" text and
its HelpText is the menu label of the action that activation will perform. Bulk toggles
(`HandleToggleActions`) announce the same sentence as the toast — `HandleToggle` already
did that for a single row.

`Navigate`'s sibling loops carry explicit braces: without them the root-child `else if`
bound to the inner `if (exists(i))` (dangling else) and a UIA client walking the tree
stopped after the first child (Search).

The focused ListRow carries `SnapshotElement::selected`, exposed as
`SelectionItemPattern.IsSelected` (plus the property directly by id) with
`SelectionContainer` = the List. The provider answers `UIA_SelectionItemPatternId` with
an `ISelectionItemProvider`; its `Select` / `AddToSelection` / `RemoveFromSelection` post
`a11y::kMessageSelectionAction` (wParam = `SelectionAction`) and the UI thread runs
`SelectOnlyRow` / `ToggleSelectionOfRow` for it. When a selection helper flips the
focused row's state it republishes the snapshot (IsSelected is snapshot data) and calls
`a11y::NotifySelectionItem` → IsSelected property-changed + ElementAddedToSelection /
ElementRemovedFromSelection.

Speech for selection changes reuses `Announce` (UIA notification) from the same helpers:
`ToggleSelectionOfRow` says "已选中/已取消选择 <name>（<hidden state>）。已选 N 项。";
`AfterRangeSelection` (Shift / Ctrl+Shift) says the count; `SelectAllRows` says all;
`ClearSelectionState` says cleared. The hidden state word (`MainWindow::StateWord`) is
always part of the row name (`a11y.rowGrouped`), single selection included; the toggle
messages repeat it because they name the item. The List still has no SelectionPattern
(CanSelectMultiple / GetSelection) — that is the next step and needs more than one row
element in the tree.

## Off-screen rendering

`RenderToPng` creates its own WIC bitmap render target at a fixed size and DPI and runs
the same `Draw()` through it. It exercises the real drawing and layout code without a
window, a device, or a desktop — which is why the screenshots in this repository are a
rendering regression test as much as documentation.

`--capture` is different: it shows the real window and copies its rectangle off the
screen with `BitBlt`, so it exercises the swap chain, DirectComposition and DWM as well.

## Performance notes

- One `Present` per repaint, paced at the monitor's refresh.
- Nothing animates. The only periodic work is the search caret's blink — a 530 ms timer
  that runs while the search box has focus and invalidates the window. The toast uses a
  one-shot 6 s timer, and a 1 s timer announces the search text to a screen reader after
  typing stops.
- Text formats and brushes are cached, and `entries_` is only rebuilt when the model
  changes.
- A full Start menu of ~350 entries costs one scan (on a worker thread) and a display
  list of ~360 entries; drawing touches only the ~15 that are visible.
