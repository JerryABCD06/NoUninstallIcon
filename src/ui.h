// Main application window: custom Fluent-styled list built on Direct2D.
#pragma once

#include "common.h"
#include "model.h"
#include "paint.h"
#include "gfx.h"
#include "a11y.h"

struct UiCallbacks
{
    std::function<void(int itemIndex, bool hidden)> toggleItem;
    // The same for a set of items as one transaction (multi-selection, Space).
    std::function<void(const std::vector<int>& itemIndices, bool hidden)> toggleItems;
    // Flip each item of the set on its own (the mixed selection's "invert").
    std::function<void(const std::vector<int>& itemIndices)> invertItems;
    std::function<void()> rescan;
    std::function<void(AutostartMode)> autostartChanged;
    std::function<void(const std::wstring&)> languageChanged;
    std::function<void(FilterMode)> filterChanged;
    std::function<void()> restoreAll;
    std::function<void(bool hide)> hideUninstallGroup;
    std::function<void()> undo;
    std::function<void(int itemIndex)> openLocation;
    std::function<void()> scanDone;
    std::function<void(bool ok, AutostartMode mode)> autostartDone;
};

enum class FocusTarget
{
    Search,
    List,
    Rescan,
    RestoreAll,
    HideUninstall,
    Autostart,
    Language,
    About,
    SelectionCheck,  // the footer tri-state checkbox (only while multi-selecting)
    Filter,          // the funnel button (the flyout has its own focus scope)
};

// The tone of the toast. The WinUI InfoBar idea: a severity-coloured disc with an
// inverse glyph on the left of a neutral card.
enum class ToastSeverity
{
    Info,
    Success,
    Error,
};

class MainWindow
{
public:
    bool Create(HINSTANCE instance, int showCommand);
    HWND Handle() const { return hwnd_; }

    void SetModel(Model* model);
    void ModelChanged();
    void RebuildDisplay();
    void ApplyTheme();
    void SetAutostartMode(AutostartMode mode);
    AutostartMode GetAutostartMode() const { return autostart_; }
    // Applies a language without notifying the owner, for rolling back a change
    // that could not be saved.
    void SetLanguageQuiet(const std::wstring& code);
    void SetLoading(bool loading);
    void ShowToast(const std::wstring& text, bool undoable, ToastSeverity severity = ToastSeverity::Info);
    void Invalidate() const;
    void FocusSearch();
    void RefreshText();
    void SetAboutOpen(bool open);
    void SetPreviewQuery(const std::wstring& text);
    void SetPreviewFocus(int index);
    void SetPreviewScroll(int pixels) { previewScroll_ = static_cast<float>(pixels); }
    bool IsAboutOpen() const { return aboutOpen_; }

    // Off-screen rendering (used by --screenshot).
    bool InitOffscreen();
    void RenderTo(ID2D1RenderTarget* target, float width, float height, bool dark);

    UiCallbacks callbacks;

private:
    struct Entry
    {
        bool header = false;
        int value = 0;  // group index for headers, row index for items
        float top = 0.0f;
        float height = 0.0f;
    };

    // The sticky group header at a given scroll offset. Computed once and used by
    // everything that needs it: drawing, hit testing, keyboard navigation and the
    // focus ring, so they cannot disagree.
    struct PinnedHeader
    {
        int index = -1;    // index into entries_, or -1 when no header is pinned
        float top = 0.0f;  // client-space top of the band; above layout.list.top while
                           // the next header pushes it out
    };

    struct Layout
    {
        D2D1_RECT_F title{};
        D2D1_RECT_F subtitle{};
        D2D1_RECT_F search{};
        D2D1_RECT_F searchText{};
        D2D1_RECT_F filterButton{};
        D2D1_RECT_F rescan{};
        D2D1_RECT_F restoreAll{};
        D2D1_RECT_F list{};
        D2D1_RECT_F footer{};
        D2D1_RECT_F footerCheck{};  // the tri-state box shown while multi-selecting
        D2D1_RECT_F language{};
        D2D1_RECT_F autostartLabel{};
        D2D1_RECT_F autostartCombo{};
        D2D1_RECT_F scrollbar{};
        D2D1_RECT_F toast{};
        D2D1_RECT_F toastUndo{};
        D2D1_RECT_F toastClose{};  // the dismiss ✕ at the card's right end
        D2D1_RECT_F aboutButton{};
        D2D1_RECT_F dialogCard{};
        D2D1_RECT_F dialogOk{};
        float contentHeight = 0.0f;
        float maxScroll = 0.0f;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT HandleMessage(UINT message, WPARAM wparam, LPARAM lparam);

    void OnCreate();
    void OnSize(UINT width, UINT height);
    void OnPaint();
    void OnDpiChanged(WPARAM wparam, LPARAM lparam);
    void OnMouseMove(int x, int y);
    void RefreshCursor(bool fromSetCursor = false);
    void OnLeftDown(int x, int y, WPARAM keys);
    void OnLeftUp(int x, int y);
    void OnRightClick(int x, int y);
    void OnMouseWheel(int delta);
    void OnKeyDown(WPARAM key);
    void OnChar(wchar_t ch);
    void OnTimer(UINT_PTR id);
    void OnImeStartComposition();
    void OnImeComposition(LPARAM flags);
    void OnImeEndComposition();
    void UpdateImePosition();

    Layout ComputeLayout() const;
    void Draw();
    void DrawHeader(const Layout& layout);
    void DrawToolbar(const Layout& layout);
    void DrawFilterButton(const Layout& layout);
    void DrawList(const Layout& layout);
    void DrawGroupHeader(const D2D1_RECT_F& rect, int group, bool sticky);
    D2D1_RECT_F GroupActionRect(const D2D1_RECT_F& header, int group);
    // The single computation of the sticky group header for a scroll offset.
    static PinnedHeader PinnedHeaderAt(const std::vector<Entry>& entries, float listTop, float scroll);
    // How much of the list top is covered by the pinned header at that offset.
    static float PinnedHeaderHeightAt(const std::vector<Entry>& entries, float listTop, float scroll);
    int HeaderGroupAtPoint(float y, D2D1_RECT_F* headerRect) const;
    // The group label under the current filter (same string the header paints and
    // the row's a11y name prefix uses).
    std::wstring GroupLabel(int group) const;
    const std::wstring& CurrentUserDisplayName() const;
    // Only the first group of the 卸载类 and 已隐藏 filters has the hide-all / restore
    // button. GroupAllHidden looks only at the rows of that group (after query).
    bool GroupHasAction(int group) const;
    bool GroupAllHidden(int group) const;
    const wchar_t* GroupActionLabel() const;
    std::wstring GroupActionAccessibleName() const;
    // The funnel button's flyout.
    struct FilterMenuGeometry
    {
        D2D1_RECT_F card{};
        D2D1_RECT_F title{};
        D2D1_RECT_F items[4]{};
    };
    FilterMenuGeometry ComputeFilterMenu();
    void DrawFilterMenu();
    void OpenFilterMenu();
    void CloseFilterMenu();
    void ApplyFilter(FilterMode mode);
    void DrawRow(const Entry& entry, const D2D1_RECT_F& rect, int rowIndex, bool selected);
    void DrawFooter(const Layout& layout);
    void DrawToast(const Layout& layout);
    void DrawScrollbar(const Layout& layout);
    void DrawAbout(const Layout& layout);
    D2D1_RECT_F AboutLinkRect(const Layout& layout);

    ID2D1Bitmap* IconFor(const std::wstring& path, int size);
    // Moves the icons this frame asked for to the front of the queue, keeping
    // their on-screen order. Called once per Draw(); without it a fast scroll
    // left the visible rows waiting behind every row scrolled past.
    void PrioritizeVisibleIcons();

    void SetSearchFocus(bool focused);
    // adoptFirstRow is for keyboard entry: with no row pointed at yet, take row 0
    // and scroll it into view. Mouse paths pass false, because fabricating a row
    // and scrolling to it moves the list out from under the click being handled.
    void SetFocusTarget(FocusTarget target, bool adoptFirstRow = false);
    void CycleFocus(bool backwards);
    void HandleSearchKey(WPARAM key, bool ctrl, bool shift);
    void HandleListKey(WPARAM key, bool shift, bool ctrl);
    void CycleAutostart(int delta);
    void CycleLanguage(int delta);
    void ApplyLanguage(const std::wstring& code);
    void DrawFocusRing();
    // Multi-selection (size >= 2): the accent outline on every selected row.
    void DrawSelectionMarks();
    void PublishAccessibility(const Layout& layout);
    void AnnounceFocus();
public:
    void Announce(const std::wstring& text);
private:
    void StartIconWorker();
    void StopIconWorker();
    void IconWorkerMain();
    void DrainReadyIcons();
    bool HideActionRect(D2D1_RECT_F& rect);
    bool IsFocusTargetAvailable(FocusTarget target);
    void DemoteHiddenFocus();
    void ShowSearchMenu();
    size_t CaretFromX(float x, const Layout& layout);
    void InsertText(const std::wstring& text);
    void CopySelection(bool cut);
    void PasteFromClipboard();
    void DeleteSelection();
    void ClampCaret();
    std::wstring SelectedText() const;
    bool HasSelection() const { return caret_ != anchor_; }
    void UpdateQuery();
    void ScrollTo(float offset);
    void EnsureVisible(int rowIndex);
    int RowAtPoint(float y, float* rowTop) const;
    // One definition of the checkbox square, shared by DrawRow and the hit test
    // (the test grows it by kCheckHitPad).
    D2D1_RECT_F CheckboxRect(const D2D1_RECT_F& row) const;
    bool PointOnCheckbox(int row, float x, float y) const;
    // The single place that flips one row from the mouse or the keyboard:
    // checkbox click, double click, Space and Enter all mean the same thing.
    void ToggleRow(int row);

    // Multi-selection. The set is kept by shortcut key, never by row index: a
    // rescan or a search reorders the rows. anchorKey_ is the fixed end of a
    // Shift range. focusRow_ is the focus and may sit outside the selection
    // (Ctrl+arrow, Ctrl+Space).
    std::wstring RowKey(int row) const;
    int RowForKey(const std::wstring& key) const;
    bool IsSelectedRow(int row) const;
    void SelectOnlyRow(int row);
    void ExtendSelectionTo(int row);
    void AddSelectionRangeTo(int row);
    void ToggleSelectionOfRow(int row);
    // When exactly one row is selected the anchor is that row.
    void NormalizeAnchor();
    void SelectAllRows();
    void ClearSelectionState();
    void SyncSelection();
    // Space / Enter: hide every selected row, or restore it when they are all
    // hidden already. One transaction (see App::HandleToggleMany).
    void ToggleSelectedState();
    // 已隐藏 filter: a keyboard toggle moved the focused row to another group.
    // After the regroup the focus goes to the neighbour that took its place (the
    // row below in the old order; the row above when it was the last one), and
    // the single selection follows it so the next Space acts on that neighbour.
    void FocusAfterHiddenMove(const std::wstring& movedKey, int oldGroup, const std::wstring& successorKey);
    // After Shift / Ctrl+Shift re-selected a range: push the focused row's
    // IsSelected to UIA if it flipped, and say how many rows are selected now.
    void AfterRangeSelection(bool wasFocusSelected);
    // Item indices of the current selection, plus whether all of them are hidden
    // already (managed && desiredHidden).
    std::vector<int> SelectedItemIndices(bool* allHidden = nullptr) const;
    // The tri-state checkbox in the footer while more than one row is selected:
    // checked (all hidden) -> show them all; unchecked or mixed -> hide them all.
    void ToggleSelectionCheck();
    // The footer checkbox exists only while more than one row is selected.
    bool HasSelectionCheck() const { return selectedKeys_.size() > 1 && model_ && !model_->loading; }
    // The a11y state word of an item: hidden / visible / hidden by another tool.
    const wchar_t* StateWord(const ShortcutItem& item) const;
    // UIA SelectionItemPattern's Select / AddToSelection / RemoveFromSelection
    // (posted by the provider; runs on the UI thread).
    void OnSelectionAction(int action);

    void ShowLanguageMenu();
    void ShowAutostartMenu();
    void ShowContextMenu(int rowIndex, bool fromKeyboard = false);
    void ShowContextForFocus();
    void ShowSystemMenu(const POINT& screenPoint);
    bool menuOpen_ = false;
    void ClampScroll();
    void ReportError(const std::wstring& text);

    HWND hwnd_ = nullptr;
    HINSTANCE instance_ = nullptr;
    Gfx gfx_;
    Painter painter_;
    Theme theme_;
    Model* model_ = nullptr;
    AutostartMode autostart_ = AutostartMode::Off;

    std::vector<Entry> entries_;
    float contentHeightCache_ = 0.0f;
    float scroll_ = 0.0f;
    int hotRow_ = -1;
    int hotControl_ = 0;
    int focusRow_ = -1;
    std::set<std::wstring> selectedKeys_;  // the selection, by shortcut key
    std::wstring anchorKey_;               // fixed end of a Shift range
    bool searchFocused_ = false;
    bool trackingMouse_ = false;
    bool draggingThumb_ = false;
    float dragStartY_ = 0.0f;
    float dragStartScroll_ = 0.0f;

    std::wstring query_;
    std::wstring composition_;
    size_t caret_ = 0;
    size_t anchor_ = 0;
    bool selecting_ = false;
    bool caretVisible_ = true;

    bool toastVisible_ = false;
    bool toastUndoable_ = false;
    ToastSeverity toastSeverity_ = ToastSeverity::Info;
    int toastHot_ = 0;  // 0 none, 1 the undo button, 2 the close button
    std::wstring toastText_;
    bool aboutOpen_ = false;
    bool aboutFocusLink_ = false;
    bool aboutTabbed_ = false;
    // The funnel flyout: its own modal focus scope (like the About card), so no
    // keyboard input reaches the window behind it while it is open.
    bool filterMenuOpen_ = false;
    int filterMenuFocus_ = 0;  // the radio the focus scope is on (0..3)
    int filterItemHot_ = -1;   // the mouse-hovered radio
    FocusTarget focus_ = FocusTarget::Search;
    int lastAnnouncedGroup_ = -1;
    bool publishedAbout_ = false;
    float previewScroll_ = -1.0f;
    bool focusRingVisible_ = false;

    ComPtr<IWICImagingFactory> wic_;
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> icons_;

    // Icon extraction is slow enough (a .lnk has to be resolved) that doing it
    // during a paint stalls the window while scrolling. A small pool, so one slow
    // shortcut does not hold up every icon behind it.
    std::vector<std::thread> iconThreads_;
    std::once_flag iconWarmOnce_;
    std::mutex iconMutex_;
    std::condition_variable iconCv_;
    std::deque<std::wstring> iconQueue_;
    std::set<std::wstring> iconRequested_;
    std::map<std::wstring, int> iconFailed_;  // guarded by iconMutex_
    std::vector<std::pair<std::wstring, ComPtr<IWICBitmap>>> iconReady_;
    // UI thread only: the not-yet-ready paths this frame asked for, in screen order.
    std::vector<std::wstring> iconWanted_;
    bool iconStop_ = false;

    float langButtonWidth_ = 120.0f;
    float autostartLabelWidth_ = 150.0f;
    float autostartComboWidth_ = 150.0f;
    float aboutButtonWidth_ = 72.0f;
    float rescanWidth_ = 96.0f;
    float restoreAllWidth_ = 140.0f;
    float toastUndoWidth_ = 56.0f;  // measured from toast.undo in RefreshText
    float dialogWidth_ = 440.0f;
    float dialogOkWidth_ = 88.0f;

    float scale_ = 1.0f;
    int clientWidth_ = 0;
    int clientHeight_ = 0;
};
