#include "ui.h"

#include "i18n.h"

#include <uiautomation.h>
#include "util.h"

#include <imm.h>
#include <shellscalingapi.h>
#define SECURITY_WIN32
#include <sspi.h>
#include <secext.h>  // GetUserNameExW(NameDisplay); SEC_ENTRY comes from sspi.h

namespace {

// NOUI_KEYLOG=1 records every key press, to diagnose keys that never arrive.
bool gKeyLog = []() {
    wchar_t value[8]{};
    return GetEnvironmentVariableW(L"NOUI_KEYLOG", value, 8) > 0 && value[0] == L'1';
}();


constexpr float kPad = 24.0f;
constexpr float kToolbarTop = 80.0f;
constexpr float kToolbarHeight = 36.0f;
// While the clear X is shown, the last 30 DIP of the search field is its click
// area (OnLeftDown). The cursor uses the same area so it never invites an edit
// action over the clear button.
constexpr float kSearchClearHitWidth = 30.0f;
constexpr float kRowHeight = 48.0f;
constexpr float kHeaderHeight = 34.0f;

constexpr float kFooterHeight = 46.0f;
// The blank band at the top of our window where the caption used to be. The
// system caption buttons (DWM still draws them: WS_CAPTION stays, WM_NCCALCSIZE
// only gives the client the whole window) sit in its top-right; it is the drag
// area. The content is laid out below it.
constexpr float kTitleBandHeight = 32.0f;
constexpr float kRadius = 6.0f;
constexpr float kCheckLeft = 28.0f;
constexpr float kCheckSize = 20.0f;
// The checkbox is 20 DIP; the click area is grown by this much on every side.
constexpr float kCheckHitPad = 4.0f;
constexpr float kIconLeft = 64.0f;
constexpr float kTextLeft = 96.0f;

constexpr wchar_t kIconSearch[] = L"\uE721";
constexpr wchar_t kIconClear[] = L"\uE711";
constexpr wchar_t kIconRefresh[] = L"\uE72C";
constexpr wchar_t kIconCheck[] = L"\uE73E";
constexpr wchar_t kIconMinus[] = L"\uE738";  // WinUI's indeterminate CheckBox glyph
constexpr wchar_t kIconGlobe[] = L"\uE774";
constexpr wchar_t kIconInfo[] = L"\uE946";
constexpr wchar_t kIconFilter[] = L"\uE71C";  // Fluent Filter (the funnel)
constexpr wchar_t kIconError[] = L"\uE783";   // ErrorBadge (the toast error disc)
constexpr wchar_t kIconAllUsers[] = L"\uE716";  // Fluent People
// The "all users" marker sits after the title, like part of the same text line.
constexpr float kAllUsersIconGap = 6.0f;
// Segoe Fluent Icons sits a little high against Segoe UI Variable Text at the
// same 14 DIP size; this optical correction aligns the visual baseline.
constexpr float kAllUsersIconDownshift = 1.0f;
// WinUI InfoBar's own glyphs (Segoe Fluent Icons): the ring-less i / check / error X
// that are meant to sit on the filled severity disc.
constexpr wchar_t kIconToastInfo[] = L"\uF13F";
constexpr wchar_t kIconToastCheck[] = L"\uF13E";
constexpr wchar_t kIconToastError[] = L"\uF13D";

constexpr int kFilterOptionCount = 4;
constexpr FilterMode kFilterModes[kFilterOptionCount] = {FilterMode::None, FilterMode::Hidden, FilterMode::Uninstall,
                                                        FilterMode::UserScope};

int FilterModeIndex(FilterMode mode)
{
    for (int i = 0; i < kFilterOptionCount; ++i)
        if (kFilterModes[i] == mode) return i;
    return 0;
}

const wchar_t* FilterLabelKey(FilterMode mode)
{
    switch (mode)
    {
    case FilterMode::Hidden: return L"filter.hidden";
    case FilterMode::Uninstall: return L"filter.uninstall";
    case FilterMode::UserScope: return L"filter.user";
    case FilterMode::None:
    default: return L"filter.none";
    }
}

a11y::Element FilterRadioElement(int index)
{
    switch (index)
    {
    case 1: return a11y::Element::FilterHidden;
    case 2: return a11y::Element::FilterUninstall;
    case 3: return a11y::Element::FilterUser;
    default: return a11y::Element::FilterNone;
    }
}

constexpr size_t kMaxQueryLength = 200;
constexpr size_t kMaxClipboardLength = 4096;

// Icon extraction workers. SHGetFileInfo on a shortcut can take seconds when the
// target is slow (an offline network share, a cold shell icon cache): one worker
// meant every icon behind such a shortcut waited with it.
constexpr int kIconWorkers = 3;

// Retries for a path whose icon extraction still came back empty. The known
// concurrent-start shell race is handled by WarmShellIconProvider; this is the
// safety net for any other transient failure.
constexpr int kIconRetries = 3;

// The shell icon provider is not safe to initialize from several threads at
// once. On a fresh process SHGetFileInfo can fail for all but one of the first
// concurrent callers (GetLastError 0, 298 or 15106) until one call has completed.
// A serialized warm-up of this executable before the workers take real work
// closes that window; the worker pool then runs concurrently as before.
void WarmShellIconProvider()
{
    SHFILEINFOW info{};
    const std::wstring& exePath = GetExePath();
    const bool gotIcon =
        SHGetFileInfoW(exePath.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) && info.hIcon;
    LogLineF(L"icon: shell provider warm-up %s", gotIcon ? L"ok" : L"failed");
    if (info.hIcon) DestroyIcon(info.hIcon);
}


constexpr wchar_t kAuthorUrl[] = L"https://github.com/JerryABCD06/";
constexpr wchar_t kAuthorDisplay[] = L"github.com/JerryABCD06";

D2D1_RECT_F Rect(float left, float top, float right, float bottom)
{
    return D2D1_RECT_F{left, top, right, bottom};
}

D2D1_RECT_F Inset(const D2D1_RECT_F& rect, float dx, float dy)
{
    return Rect(rect.left + dx, rect.top + dy, rect.right - dx, rect.bottom - dy);
}

bool ContainsPoint(const D2D1_RECT_F& rect, float x, float y)
{
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

float ClampF(float value, float low, float high)
{
    return value < low ? low : (value > high ? high : value);
}

std::wstring ModeLabel(AutostartMode mode)
{
    switch (mode)
    {
    case AutostartMode::Once: return i18n::T(L"autostart.once");
    case AutostartMode::Watch: return i18n::T(L"autostart.watch");
    case AutostartMode::Silent: return i18n::T(L"autostart.silent");
    default: return i18n::T(L"autostart.off");
    }
}

}  // namespace

bool MainWindow::Create(HINSTANCE instance, int showCommand)
{
    instance_ = instance;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"NoUninstallIcon.MainWindow";
    wc.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    wc.hIconSm = wc.hIcon;
    if (!RegisterClassExW(&wc)) return false;

    DWORD style = WS_OVERLAPPEDWINDOW;
    DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP;
    RECT bounds{0, 0, 1040, 760};
    AdjustWindowRectExForDpi(&bounds, style, FALSE, exStyle, 96);

    hwnd_ = CreateWindowExW(exStyle, wc.lpszClassName, i18n::T(L"app.title"), style, CW_USEDEFAULT,
                            CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top, nullptr,
                            nullptr, instance, this);
    if (!hwnd_) return false;

    ShowWindow(hwnd_, showCommand);
    UpdateWindow(hwnd_);
    return true;
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    MainWindow* self = nullptr;
    if (message == WM_NCCREATE)
    {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<MainWindow*>(create->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    else
    {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (!self) return DefWindowProcW(hwnd, message, wparam, lparam);
    return self->HandleMessage(message, wparam, lparam);
}

LRESULT MainWindow::HandleMessage(UINT message, WPARAM wparam, LPARAM lparam)
{
    // The window keeps WS_CAPTION and reclaims only the caption band in
    // WM_NCCALCSIZE, so the caption buttons DWM draws are still the system's.
    // The DWM gets first claim on every message: that is what drives their
    // hover / press visuals and the Snap Layouts flyout. It declines most
    // messages, which then take the normal path below.
    LRESULT dwmResult = 0;
    if (DwmDefWindowProc(hwnd_, message, wparam, lparam, &dwmResult)) return dwmResult;

    switch (message)
    {
    case WM_CREATE:
        OnCreate();
        return 0;
    case WM_PAINT:
        OnPaint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        OnSize(LOWORD(lparam), HIWORD(lparam));
        return 0;
    case WM_DPICHANGED:
        OnDpiChanged(wparam, lparam);
        return 0;
    case WM_SETTINGCHANGE:
        ApplyTheme();
        Invalidate();
        return 0;
    case WM_MOUSEMOVE:
        OnMouseMove(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        return 0;
    case WM_MOUSELEAVE:
        hotRow_ = -1;
        toastHot_ = 0;
        filterItemHot_ = -1;
        trackingMouse_ = false;  // ask for TME_LEAVE again next time the pointer enters
        Invalidate();
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(hwnd_);
        OnLeftDown(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), wparam);
        return 0;
    case WM_LBUTTONUP:
        OnLeftUp(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        return 0;
    case WM_RBUTTONUP:
        OnRightClick(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        return 0;
    case WM_NCRBUTTONUP:
        // A real right-click on the caption band arrives as NC messages with
        // HTCAPTION (our WM_NCHITTEST gives the band that code). DefWindowProc's
        // default would show the system menu here but it comes to nothing (its
        // popup fails while PowerToys' Always On Top is running), so do it
        // ourselves: the cloned system menu from ShowSystemMenu.
        if (wparam == HTCAPTION || wparam == HTSYSMENU)
        {
            ShowSystemMenu(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            return 0;
        }
        break;
    case WM_LBUTTONDBLCLK:
    {
        float x = static_cast<float>(GET_X_LPARAM(lparam)) / scale_;
        float y = static_cast<float>(GET_Y_LPARAM(lparam)) / scale_;
        // The second press arrives as WM_LBUTTONDBLCLK instead of WM_LBUTTONDOWN,
        // so the guards at the top of OnLeftDown do not run for it: an overlay
        // (About card, filter flyout, toast) or the scrollbar would let a double
        // click act on the row underneath.
        if (aboutOpen_ || filterMenuOpen_) return 0;
        const Layout layout = ComputeLayout();
        if (toastVisible_ && ContainsPoint(layout.toast, x, y)) return 0;
        if (contentHeightCache_ > (layout.list.bottom - layout.list.top) + 1.0f &&
            ContainsPoint(layout.scrollbar, x, y))
            return 0;
        D2D1_RECT_F band{};
        if (HeaderGroupAtPoint(y, &band) >= 0) return 0;  // the header is on top
        int row = RowAtPoint(y, nullptr);
        if (row < 0 || !model_) return 0;
        // A double click on the checkbox is two presses on the checkbox: the first
        // one already toggled, and this message stands in for the second press.
        // Acting on it again would flip the row straight back.
        if (PointOnCheckbox(row, x, y)) return 0;
        ToggleRow(row);
        return 0;
    }
    case WM_CAPTURECHANGED:
        // Losing capture (alt-tab, a menu) must not leave a drag half-armed.
        selecting_ = false;
        draggingThumb_ = false;
        RefreshCursor();
        return 0;
    case WM_MOUSEWHEEL:
        OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wparam));
        return 0;
    case WM_KEYDOWN:
        if (gKeyLog || wparam == VK_APPS || wparam == VK_F10) LogLineF(L"key: down vk=%02X focus=%d", static_cast<unsigned>(wparam), static_cast<int>(focus_));
        OnKeyDown(wparam);
        return 0;
    case WM_SYSKEYDOWN:
        if (gKeyLog || wparam == VK_APPS || wparam == VK_F10) LogLineF(L"key: sys  vk=%02X focus=%d", static_cast<unsigned>(wparam), static_cast<int>(focus_));
        // F10 and the menu key can arrive as system keys when modified.
        if (wparam == VK_F10 || wparam == VK_APPS)
        {
            OnKeyDown(wparam);
            return 0;
        }
        break;
    case WM_CHAR:
        OnChar(static_cast<wchar_t>(wparam));
        return 0;
    case WM_CONTEXTMENU:
    {
        // A right click on the caption band arrives here through DefWindowProc's
        // WM_NCRBUTTONUP → WM_CONTEXTMENU. That strip is the caption: it opens
        // the Windows system menu (restore / move / size / minimize / maximize /
        // close), not the list's context menu.
        if (lparam != -1)
        {
            POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            POINT client = pt;
            ScreenToClient(hwnd_, &client);
            const float fx = static_cast<float>(client.x) / scale_;
            const float fy = static_cast<float>(client.y) / scale_;
            if (fy >= 0.0f && fy < kTitleBandHeight && fx >= 0.0f &&
                fx < static_cast<float>(clientWidth_) / scale_)
            {
                ShowSystemMenu(pt);
                return 0;
            }
        }
        LogLineF(L"key: ctxmenu focus=%d lparam=%ld", static_cast<int>(focus_), static_cast<long>(static_cast<INT_PTR>(lparam)));
        // DefWindowProc turns a menu key it does not recognise into this, which
        // is how the touch keyboard delivers it.
        ShowContextForFocus();
        return 0;
    }
    case WM_TIMER:
        OnTimer(wparam);
        return 0;
    case WM_APP_SCAN_DONE:
        if (callbacks.scanDone) callbacks.scanDone();
        return 0;
    case WM_APP_ICON_READY:
        DrainReadyIcons();
        return 0;
    case WM_APP_AUTOSTART_DONE:
        if (callbacks.autostartDone)
            callbacks.autostartDone(wparam != 0, static_cast<AutostartMode>(static_cast<int>(lparam)));
        return 0;
    case a11y::kMessageToggleSelection:
        if (HasSelectionCheck()) ToggleSelectionCheck();  // UIA Toggle() on the footer checkbox
        return 0;
    case a11y::kMessageSelectionAction:
        OnSelectionAction(static_cast<int>(wparam));  // UIA SelectionItemPattern action
        return 0;
    case a11y::kMessageFilterSelect:
        // UIA Select() on one of the filter radios.
        if (filterMenuOpen_ && wparam >= 1 && wparam <= static_cast<WPARAM>(kFilterOptionCount))
            ApplyFilter(kFilterModes[wparam - 1]);
        return 0;
    case WM_IME_STARTCOMPOSITION:
        OnImeStartComposition();
        return 0;
    case WM_IME_COMPOSITION:
        OnImeComposition(lparam);
        return 0;
    case WM_IME_ENDCOMPOSITION:
        OnImeEndComposition();
        return 0;
    case WM_IME_CHAR:
        // Already delivered through WM_IME_COMPOSITION; letting DefWindowProc
        // translate it would insert every character twice.
        return 0;
    case WM_GETOBJECT:
        return a11y::HandleGetObject(hwnd_, wparam, lparam);
    case WM_GETMINMAXINFO:
    {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        info->ptMinTrackSize.x = static_cast<LONG>(820 * scale_);
        info->ptMinTrackSize.y = static_cast<LONG>(560 * scale_);
        return 0;
    }
    case WM_SETCURSOR:
    {
        // RefreshCursor is the single rule for the client-area cursor. It also
        // runs after state changes, so a stationary pointer does not keep a
        // cursor from the layer or editable area it was over before.
        if (LOWORD(lparam) == HTCLIENT)
        {
            RefreshCursor(true);
            return TRUE;
        }
        break;
    }
    case WM_NCCALCSIZE:
        if (wparam == TRUE)
        {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
            // The client is the window rect without the invisible resize border on
            // the left / right / bottom — the visible frame a window shows. (A
            // client covering the whole window rect was wider than the frame DWM
            // lays the caption buttons out against: a gap beside the close
            // button's hover fill in the normal state, and content too close to
            // the left / right / bottom screen edges when maximized.) The top
            // stays at the window top: our own band replaces the caption. When
            // maximized the window rect's top overhangs the work area by the
            // resize border, and that overhang must stay in the client: leaving a
            // non-client strip along the top makes DwmDefWindowProc decline the
            // caption-button hit test there (the buttons then get a tooltip but
            // no hover animation).
            //
            // WS_CAPTION is kept in the style throughout: that is what makes DWM
            // go on drawing the real minimize / maximize / close buttons over our
            // client (and report them in DWMWA_CAPTION_BUTTON_BOUNDS).
            const UINT dpi = GetDpiForWindow(hwnd_);
            const int bx = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) +
                           GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            const int by = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) +
                           GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            params->rgrc[0].left += bx;
            params->rgrc[0].right -= bx;
            params->rgrc[0].bottom -= by;
            return 0;
        }
        break;
    case WM_NCHITTEST:
    {
        // With the client covering the window the system no longer hit-tests the
        // frame, so do it: the caption buttons are still DWM's (their real HT
        // codes → click, Snap Layouts flyout); the blank top band is the caption
        // (drag, double-click, system menu); the outer edge resizes; the rest is
        // ordinary client. (DwmDefWindowProc has already declined this message
        // at the top of HandleMessage.)
        POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        RECT wr{};
        GetWindowRect(hwnd_, &wr);
        const int x = pt.x - wr.left;
        const int y = pt.y - wr.top;
        const int w = wr.right - wr.left;
        const int h = wr.bottom - wr.top;

        RECT buttons{};
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd_, DWMWA_CAPTION_BUTTON_BOUNDS, &buttons, sizeof(buttons))) &&
            buttons.right > buttons.left && buttons.bottom > buttons.top &&
            x >= buttons.left && x < buttons.right && y >= buttons.top && y < buttons.bottom)
        {
            const int slot = (x - buttons.left) * 3 / (buttons.right - buttons.left);
            return slot == 0 ? HTMINBUTTON : (slot == 1 ? HTMAXBUTTON : HTCLOSE);
        }

        if (!IsZoomed(hwnd_))
        {
            const UINT dpi = GetDpiForWindow(hwnd_);
            const int bx = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) +
                           GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            const int by = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) +
                           GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            const bool left = x < bx, right = x >= w - bx, top = y < by, bottom = y >= h - by;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }

        // Client coordinates: when maximized our client starts inside the window
        // rect by the resize-border amount, while wr is the overhanging rect.
        POINT origin{};
        ClientToScreen(hwnd_, &origin);
        if (pt.y - origin.y < static_cast<int>(kTitleBandHeight * scale_)) return HTCAPTION;
        break;  // DefWindowProc → HTCLIENT for the content
    }
    case WM_DESTROY:
        a11y::Uninstall();
        StopIconWorker();
        GfxDestroy(gfx_);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
}

void MainWindow::OnCreate()
{
    painter_.Init();
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic_.GetAddressOf()));
    scale_ = static_cast<float>(GetDpiForWindow(hwnd_)) / 96.0f;

    RECT client{};
    GetClientRect(hwnd_, &client);
    clientWidth_ = static_cast<int>(client.right - client.left);
    clientHeight_ = static_cast<int>(client.bottom - client.top);

    gfx_.dpi = scale_ * 96.0f;
    GfxCreate(gfx_, hwnd_, static_cast<UINT>(clientWidth_), static_cast<UINT>(clientHeight_), gfx_.dpi);

    a11y::Install(hwnd_);
    StartIconWorker();
    ApplyTheme();
    RefreshText();
    SetFocusTarget(FocusTarget::Search);
    focusRingVisible_ = false;
}

void MainWindow::ApplyTheme()
{
    theme_ = MakeTheme(IsSystemDarkMode());
    BOOL dark = theme_.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    int corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    int backdrop = DWMSBT_MAINWINDOW;
    DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd_, &margins);
    // Popup menus owned by this window are drawn by the theme engine, not by
    // Direct2D, so they need telling about the dark mode separately.
    ApplyNativeDarkMode(hwnd_, theme_.dark);
    Invalidate();
}

void MainWindow::OnSize(UINT width, UINT height)
{
    if (width == 0 || height == 0) return;
    clientWidth_ = static_cast<int>(width);
    clientHeight_ = static_cast<int>(height);
    if (gfx_.swapChain) GfxResize(gfx_, width, height, scale_ * 96.0f);
    ClampScroll();
    Invalidate();
}

void MainWindow::OnDpiChanged(WPARAM wparam, LPARAM lparam)
{
    scale_ = static_cast<float>(HIWORD(wparam)) / 96.0f;
    const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
    SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                 suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
    RefreshText();
}

void MainWindow::OnPaint()
{
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd_, &ps);
    if (gfx_.dc)
    {
        GfxBegin(gfx_);
        painter_.SetTarget(gfx_.dc.Get());
        painter_.SetScale(scale_);
        Draw();
        GfxEnd(gfx_);
    }
    EndPaint(hwnd_, &ps);
    (void)dc;
}

void MainWindow::Invalidate() const
{
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SetModel(Model* model)
{
    model_ = model;
    RebuildDisplay();
    Invalidate();
}

void MainWindow::ModelChanged()
{
    RebuildDisplay();
    Invalidate();
}

void MainWindow::SetLoading(bool loading)
{
    if (model_) model_->loading = loading;
    Invalidate();
}

void MainWindow::RebuildDisplay()
{
    entries_.clear();
    if (!model_) return;
    // A filter that changes the partition (已隐藏) reorders rows when an item is
    // hidden or restored, so the row index does not name the same shortcut any
    // more. Remember the key and find the same shortcut again after Recompute.
    const std::wstring focusedKey = focusRow_ >= 0 ? RowKey(focusRow_) : std::wstring();
    model_->Recompute();
    const int refound = focusedKey.empty() ? -1 : RowForKey(focusedKey);

    int lastGroup = -1;
    float y = 0.0f;
    for (int row = 0; row < model_->RowCount(); ++row)
    {
        int group = model_->GroupOfRow(row);
        if (group != lastGroup)
        {
            if (!entries_.empty()) y += 10.0f;
            Entry header;
            header.header = true;
            header.value = group;
            header.top = y;
            header.height = kHeaderHeight;
            entries_.push_back(header);
            y += kHeaderHeight;
            lastGroup = group;
        }
        Entry entry;
        entry.header = false;
        entry.value = row;
        entry.top = y;
        entry.height = kRowHeight;
        entries_.push_back(entry);
        y += kRowHeight;
    }
    contentHeightCache_ = y;
    if (refound >= 0) focusRow_ = refound;
    else if (!focusedKey.empty()) focusRow_ = -1;  // the focused shortcut is filtered out
    ClampScroll();
    if (focusRow_ >= model_->RowCount()) focusRow_ = model_->RowCount() - 1;
    // Rows appear after the scan; give the focused list something to point at.
    if (focus_ == FocusTarget::List && focusRow_ < 0 && model_->RowCount() > 0) focusRow_ = 0;
    SyncSelection();
    // The group action button can vanish with the rebuild: under the 已隐藏 filter
    // "全部取消隐藏" empties the group it lives on (and a filter change may remove
    // it too). Do not leave the keyboard focus on a control that is not there.
    DemoteHiddenFocus();
}

void MainWindow::ClampScroll()
{
    float height = static_cast<float>(clientHeight_) / scale_;
    float view = height - (kFooterHeight + kTitleBandHeight + 136.0f);
    if (view < 0.0f) view = 0.0f;
    float maxScroll = std::max(0.0f, contentHeightCache_ - view);
    scroll_ = ClampF(scroll_, 0.0f, maxScroll);
}

void MainWindow::UpdateQuery()
{

    // Announce the field once the typing pauses; every edit restarts the wait.
    if (hwnd_ && searchFocused_) SetTimer(hwnd_, 3, 1000, nullptr);
    ClampCaret();
    if (!model_) return;
    model_->query = query_;
    RebuildDisplay();
    scroll_ = 0.0f;
    Invalidate();
    RefreshCursor();
}

void MainWindow::FocusSearch()
{
    SetSearchFocus(true);
}

void MainWindow::SetSearchFocus(bool focused)
{
    SetFocusTarget(focused ? FocusTarget::Search : FocusTarget::List);
}

void MainWindow::OnTimer(UINT_PTR id)
{
    if (id == 1)
    {
        caretVisible_ = !caretVisible_;
        Invalidate();
    }
    else if (id == 2)
    {
        KillTimer(hwnd_, 2);
        toastVisible_ = false;
        toastHot_ = 0;
        Invalidate();
    }
    else if (id == 3)
    {
        // A newer notification replaces whatever is still being spoken.
        KillTimer(hwnd_, 3);
        if (searchFocused_ && !query_.empty()) a11y::Notify(query_);
    }
}

void MainWindow::RefreshText()
{
    if (!painter_.DWrite()) return;  // called before the painter is ready
    if (hwnd_) SetWindowTextW(hwnd_, i18n::T(L"app.title"));

    std::wstring langName;
    for (const auto& lang : i18n::Available())
    {
        if (EqualsI(lang.code, i18n::CurrentCode())) langName = lang.nativeName;
    }
    if (langName.empty()) langName = i18n::CurrentCode();

    IDWriteTextFormat* smallFormat = painter_.Format(12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    langButtonWidth_ = 12.0f + 16.0f + 8.0f + painter_.TextWidth(langName, smallFormat, 200.0f) + 8.0f + 10.0f + 12.0f;

    IDWriteTextFormat* labelFormat = painter_.Format(12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    autostartLabelWidth_ = std::min(320.0f, painter_.TextWidth(i18n::T(L"toggle.autostart"), labelFormat, 320.0f));

    // Size the combo to the widest of the three modes so switching does not
    // make the footer jump around.
    float modeWidth = 0.0f;
    for (const wchar_t* text : {i18n::T(L"autostart.off"), i18n::T(L"autostart.once"), i18n::T(L"autostart.watch"), i18n::T(L"autostart.silent")})
        modeWidth = std::max(modeWidth, painter_.TextWidth(text, labelFormat, 320.0f));
    autostartComboWidth_ = modeWidth + 34.0f;

    IDWriteTextFormat* aboutFormat = painter_.Format(12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    aboutButtonWidth_ = painter_.TextWidth(i18n::T(L"about.button"), aboutFormat, 260.0f) + 44.0f;

    // Toolbar buttons size themselves to their label so a longer translation
    // does not leave one button visibly wider than the other.
    rescanWidth_ = std::max(72.0f, painter_.TextWidth(i18n::T(L"action.rescan"), aboutFormat, 320.0f) + 24.0f);
    restoreAllWidth_ = std::max(72.0f, painter_.TextWidth(i18n::T(L"action.restore_all"), aboutFormat, 320.0f) + 24.0f);

    // The toast's Undo button: a Fluent link-style button sized to its label
    // ("Rückgängig" is much wider than "撤销"), with 24 DIP of horizontal padding.
    toastUndoWidth_ = std::max(56.0f, painter_.TextWidth(i18n::T(L"toast.undo"),
                                                         painter_.Format(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD), 240.0f) +
                                         24.0f);

    // The About card grows with its longest line instead of clipping it.
    {
        IDWriteTextFormat* titleFormat = painter_.Format(20.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                         L"Segoe UI Variable Display");
        IDWriteTextFormat* bodyFormat = painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
        float titleWidth = painter_.TextWidth(i18n::T(L"about.title"), titleFormat, 640.0f);
        float freeWidth = painter_.TextWidth(i18n::T(L"about.free"), bodyFormat, 640.0f);
        float licenseWidth = painter_.TextWidth(i18n::T(L"about.license"), bodyFormat, 640.0f);
        float authorWidth = painter_.TextWidth(i18n::T(L"about.author"), bodyFormat, 320.0f) +
                            painter_.TextWidth(i18n::T(L"about.author_name"), bodyFormat, 320.0f) + 6.0f;
        float widest = std::max(std::max(titleWidth, freeWidth), std::max(licenseWidth, authorWidth));
        dialogWidth_ = std::min(640.0f, std::max(440.0f, widest + 2.0f * kPad));
        dialogOkWidth_ = std::max(88.0f, painter_.TextWidth(i18n::T(L"about.ok"), bodyFormat, 240.0f) + 32.0f);
    }

    Invalidate();
}

void MainWindow::SetAutostartMode(AutostartMode mode)
{
    autostart_ = mode;
    RefreshText();
}

MainWindow::Layout MainWindow::ComputeLayout() const
{
    Layout layout;
    float width = static_cast<float>(clientWidth_) / scale_;
    float height = static_cast<float>(clientHeight_) / scale_;

    // Our own top band, where the window would have had its caption. The system
    // caption buttons (DWM still draws them because WS_CAPTION stays) live in the
    // top-right of it; the rest is the drag area. Everything below is the content.
    const float top = kTitleBandHeight;
    layout.title = Rect(kPad, top + 12.0f, width - kPad, top + 46.0f);
    layout.subtitle = Rect(kPad, top + 46.0f, width - kPad, top + 64.0f);
    const float toolbarTop = top + kToolbarTop;
    layout.search = Rect(kPad, toolbarTop, kPad + 380.0f, toolbarTop + kToolbarHeight);
    layout.searchText = Rect(layout.search.left + 34.0f, layout.search.top, layout.search.right - 30.0f,
                             layout.search.bottom);
    // The funnel button sits right after the search field (a 32 DIP square,
    // vertically centred in the 36 DIP toolbar row).
    layout.filterButton = Rect(layout.search.right + 8.0f, toolbarTop + 2.0f, layout.search.right + 40.0f,
                               toolbarTop + kToolbarHeight - 2.0f);

    float rightEdge = width - kPad;
    layout.rescan = Rect(rightEdge - rescanWidth_, toolbarTop, rightEdge, toolbarTop + kToolbarHeight);
    layout.restoreAll = Rect(layout.rescan.left - 8.0f - restoreAllWidth_, toolbarTop, layout.rescan.left - 8.0f,
                             toolbarTop + kToolbarHeight);

    layout.list = Rect(0.0f, top + 136.0f, width, height - kFooterHeight);
    layout.footer = Rect(0.0f, height - kFooterHeight, width, height);
    layout.scrollbar = Rect(width - 12.0f, layout.list.top + 4.0f, width - 4.0f, layout.list.bottom - 4.0f);

    float midY = height - kFooterHeight * 0.5f;
    // While multi-selecting, the footer carries a tri-state checkbox in the same
    // column as the row checkboxes (same x, same size).
    layout.footerCheck = Rect(kCheckLeft, midY - kCheckSize * 0.5f, kCheckLeft + kCheckSize,
                              midY + kCheckSize * 0.5f);
    layout.language = Rect(rightEdge - langButtonWidth_, midY - 15.0f, rightEdge, midY + 15.0f);

    float comboRight = layout.language.left - 16.0f;
    layout.autostartCombo = Rect(comboRight - autostartComboWidth_, midY - 15.0f, comboRight, midY + 15.0f);
    float labelRight = layout.autostartCombo.left - 8.0f;
    layout.autostartLabel = Rect(labelRight - autostartLabelWidth_, midY - 12.0f, labelRight, midY + 12.0f);

    // Fluent InfoBar-like toast: 48 DIP tall, a measured Undo button and a 32 DIP
    // dismiss button at the right end (both inset 8 from the card edge).
    float toastWidth = std::min(680.0f, width - 64.0f);
    layout.toast = Rect((width - toastWidth) * 0.5f, layout.footer.top - 64.0f,
                        (width + toastWidth) * 0.5f, layout.footer.top - 16.0f);
    const float toastRight = layout.toast.right - 8.0f;
    layout.toastClose = Rect(toastRight - 32.0f, layout.toast.top + 8.0f, toastRight, layout.toast.bottom - 8.0f);
    const float toastUndoRight = layout.toastClose.left - 4.0f;
    layout.toastUndo = Rect(toastUndoRight - toastUndoWidth_, layout.toast.top + 8.0f, toastUndoRight,
                            layout.toast.bottom - 8.0f);

    layout.aboutButton = Rect(width - kPad - aboutButtonWidth_, top + 12.0f, width - kPad, top + 48.0f);

    const float dialogWidth = dialogWidth_;
    const float dialogHeight = 232.0f;
    layout.dialogCard = Rect((width - dialogWidth) * 0.5f, (height - dialogHeight) * 0.5f,
                             (width + dialogWidth) * 0.5f, (height + dialogHeight) * 0.5f);
    layout.dialogOk = Rect(layout.dialogCard.right - kPad - dialogOkWidth_, layout.dialogCard.bottom - kPad - 32.0f,
                           layout.dialogCard.right - kPad, layout.dialogCard.bottom - kPad);
    return layout;
}

void MainWindow::Draw()
{
    iconWanted_.clear();
    Layout layout = ComputeLayout();
    DrawHeader(layout);
    DrawToolbar(layout);
    DrawFilterButton(layout);
    DrawList(layout);
    DrawFooter(layout);
    DrawFocusRing();
    DrawSelectionMarks();
    PublishAccessibility(layout);
    if (toastVisible_) DrawToast(layout);
    if (aboutOpen_) DrawAbout(layout);
    if (filterMenuOpen_) DrawFilterMenu();
    PrioritizeVisibleIcons();
}

void MainWindow::DrawHeader(const Layout& layout)
{
    painter_.Text(i18n::T(L"app.title"), painter_.Format(24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                        L"Segoe UI Variable Display"),
                  layout.title, theme_.text);
    painter_.Text(i18n::T(L"app.subtitle"), painter_.Format(12.5f, DWRITE_FONT_WEIGHT_NORMAL), layout.subtitle,
                  theme_.textDim);

    // Accent-coloured header command with the Fluent "Info" glyph.
    if (hotControl_ == 6) painter_.FillRound(layout.aboutButton, 4.0f, theme_.hover);
    const D2D1_RECT_F& about = layout.aboutButton;
    painter_.Text(kIconInfo, painter_.IconFormat(15.0f),
                  Rect(about.left + 10.0f, about.top, about.left + 26.0f, about.bottom), theme_.accent,
                  DWRITE_TEXT_ALIGNMENT_CENTER, false);
    painter_.Text(i18n::T(L"about.button"), painter_.Format(12.5f, DWRITE_FONT_WEIGHT_NORMAL),
                  Rect(about.left + 32.0f, about.top, about.right - 10.0f, about.bottom), theme_.accent,
                  DWRITE_TEXT_ALIGNMENT_LEADING);
}

void MainWindow::DrawToolbar(const Layout& layout)
{
    // Search field.
    painter_.FillRound(layout.search, kRadius, theme_.controlFill);
    painter_.StrokeRound(layout.search, kRadius, searchFocused_ ? theme_.accent : theme_.controlBorder,
                         searchFocused_ ? 1.4f : 0.0f);

    D2D1_RECT_F iconRect = Rect(layout.search.left + 10.0f, layout.search.top, layout.search.left + 30.0f,
                                layout.search.bottom);
    painter_.Text(kIconSearch, painter_.IconFormat(14.0f), iconRect, theme_.textDim,
                  DWRITE_TEXT_ALIGNMENT_CENTER, false);

    IDWriteTextFormat* textFormat = painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
    const D2D1_RECT_F textRect = layout.searchText;

    float caretX = textRect.left + painter_.TextWidth(query_.substr(0, caret_), textFormat);

    if (query_.empty() && composition_.empty())
    {
        painter_.Text(i18n::T(L"search.placeholder"), textFormat, textRect, theme_.textFaint);
    }
    else
    {
        painter_.PushClip(textRect);

        if (HasSelection())
        {
            size_t from = std::min(caret_, anchor_);
            size_t to = std::max(caret_, anchor_);
            float x1 = textRect.left + painter_.TextWidth(query_.substr(0, from), textFormat);
            float x2 = textRect.left + painter_.TextWidth(query_.substr(0, to), textFormat);
            painter_.FillRect(Rect(x1, textRect.top + 7.0f, x2, textRect.bottom - 7.0f),
                              WithAlpha(theme_.accent, 0.30f));
        }

        if (composition_.empty())
        {
            painter_.Text(query_, textFormat, textRect, theme_.text);
        }
        else
        {
            painter_.Text(query_.substr(0, caret_), textFormat, textRect, theme_.text);
            float compositionWidth = painter_.TextWidth(composition_, textFormat);
            painter_.Text(composition_, textFormat,
                          Rect(caretX, textRect.top, caretX + compositionWidth + 4.0f, textRect.bottom),
                          theme_.text, DWRITE_TEXT_ALIGNMENT_LEADING, false);
            painter_.Line(D2D1::Point2F(caretX, textRect.bottom - 8.0f),
                          D2D1::Point2F(caretX + compositionWidth, textRect.bottom - 8.0f), theme_.accent, 1.0f);
            if (caret_ < query_.size())
                painter_.Text(query_.substr(caret_), textFormat,
                              Rect(caretX + compositionWidth, textRect.top, textRect.right, textRect.bottom),
                              theme_.text, DWRITE_TEXT_ALIGNMENT_LEADING, false);
            caretX += compositionWidth;
        }

        painter_.PopClip();
    }

    if (searchFocused_ && caretVisible_ && composition_.empty())
    {
        float clamped = ClampF(caretX + 0.5f, textRect.left, layout.search.right - 8.0f);
        painter_.Line(D2D1::Point2F(clamped, layout.search.top + 9.0f),
                      D2D1::Point2F(clamped, layout.search.bottom - 9.0f), theme_.accent, 1.2f);
    }

    if (!query_.empty() || !composition_.empty())
    {
        D2D1_RECT_F clearRect = Rect(layout.search.right - 26.0f, layout.search.top + 8.0f,
                                     layout.search.right - 10.0f, layout.search.bottom - 8.0f);
        painter_.Text(kIconClear, painter_.IconFormat(10.0f), clearRect, theme_.textDim,
                      DWRITE_TEXT_ALIGNMENT_CENTER, false);
    }

    auto drawButton = [&](const D2D1_RECT_F& rect, const wchar_t* label, bool hot) {
        if (hot) painter_.FillRound(rect, kRadius, theme_.hover);
        IDWriteTextFormat* format = painter_.Format(12.5f, DWRITE_FONT_WEIGHT_NORMAL);
        D2D1_RECT_F textRect = Rect(rect.left + 12.0f, rect.top, rect.right - 12.0f, rect.bottom);
        painter_.Text(label, format, textRect, hot ? theme_.text : theme_.textDim,
                      DWRITE_TEXT_ALIGNMENT_CENTER);
    };

    drawButton(layout.rescan, i18n::T(L"action.rescan"), hotControl_ == 1);
    drawButton(layout.restoreAll, i18n::T(L"action.restore_all"), hotControl_ == 2);

    // Layout-derived: this used to be a literal 132 (old toolbar bottom 116 + 16)
    // that no longer matched once the caption band moved the content down.
    const float dividerY = layout.search.bottom + 16.0f;
    painter_.Line(D2D1::Point2F(0.0f, dividerY), D2D1::Point2F(static_cast<float>(clientWidth_) / scale_, dividerY),
                  theme_.stroke);
}

void MainWindow::DrawFilterButton(const Layout& layout)
{
    const D2D1_RECT_F& button = layout.filterButton;
    if (hotControl_ == 9) painter_.FillRound(button, 4.0f, theme_.hover);
    if (filterMenuOpen_) painter_.FillRound(button, 4.0f, theme_.pressed);
    const bool active = model_ && model_->filter != FilterMode::None;
    // A filter is in effect: the funnel goes accent coloured (the WinUI active state).
    painter_.Text(kIconFilter, painter_.IconFormat(15.0f), button, active ? theme_.accent : theme_.textDim,
                  DWRITE_TEXT_ALIGNMENT_CENTER, false);
}

MainWindow::FilterMenuGeometry MainWindow::ComputeFilterMenu()
{
    FilterMenuGeometry menu;
    const Layout layout = ComputeLayout();
    const float titleHeight = 34.0f;
    const float itemHeight = 38.0f;
    const float pad = 4.0f;
    const float clientW = static_cast<float>(clientWidth_) / (scale_ > 0.0f ? scale_ : 1.0f);

    // Width follows the labels: 236 DIP was fine for the short ones, but
    // "Deinstallationsprogramme" / "Programmi di disinstallazione" (and the
    // CJK ones) need more room — the fixed text rect clipped them. Same formats
    // as DrawFilterMenu; the title has 14+14 DIP of side padding, an item label
    // starts 48+pad after the item's left edge and ends 8 DIP before its right,
    // so the label needs width-64.
    float width = 236.0f;
    {
        IDWriteTextFormat* titleFormat = painter_.Format(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        IDWriteTextFormat* itemFormat = painter_.Format(14.0f, DWRITE_FONT_WEIGHT_NORMAL);
        width = std::max(width, painter_.TextWidth(i18n::T(L"filter.title"), titleFormat, 2000.0f) + 36.0f);
        for (int i = 0; i < kFilterOptionCount; ++i)
            width = std::max(width, painter_.TextWidth(i18n::T(FilterLabelKey(kFilterModes[i])), itemFormat, 2000.0f) +
                                        72.0f);
    }
    // Never wider than the window (16 DIP of air), and never narrower than before.
    width = std::min(width, std::max(236.0f, clientW - 16.0f));
    float x = layout.filterButton.left;
    if (x + width > clientW - 8.0f) x = clientW - 8.0f - width;
    if (x < 8.0f) x = 8.0f;
    const float y = layout.filterButton.bottom + 4.0f;
    menu.card = Rect(x, y, x + width, y + titleHeight + itemHeight * kFilterOptionCount + pad);
    menu.title = Rect(x + 14.0f, y, x + width - 14.0f, y + titleHeight);
    for (int i = 0; i < kFilterOptionCount; ++i)
    {
        const float top = y + titleHeight + itemHeight * i;
        menu.items[i] = Rect(x + pad, top, x + width - pad, top + itemHeight);
    }
    return menu;
}

void MainWindow::DrawFilterMenu()
{
    const FilterMenuGeometry menu = ComputeFilterMenu();
    // Soft shadow under the card, then the Fluent flyout surface.
    painter_.FillRound(Rect(menu.card.left + 2.0f, menu.card.top + 5.0f, menu.card.right - 2.0f,
                            menu.card.bottom + 6.0f),
                       10.0f, D2D1_COLOR_F{0.0f, 0.0f, 0.0f, 0.16f});
    painter_.FillRound(menu.card, 8.0f, theme_.dialogBg);
    painter_.StrokeRound(menu.card, 8.0f, theme_.dialogStroke, 1.0f);

    painter_.Text(i18n::T(L"filter.title"), painter_.Format(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD), menu.title,
                  theme_.textDim);

    for (int i = 0; i < kFilterOptionCount; ++i)
    {
        const bool checked = model_ && model_->filter == kFilterModes[i];
        if (filterItemHot_ == i || filterMenuFocus_ == i)
            painter_.FillRound(menu.items[i], 4.0f, theme_.hover);

        const bool pointerOver = filterItemHot_ == i;
        const float cx = menu.items[i].left + 28.0f;
        const float cy = (menu.items[i].top + menu.items[i].bottom) * 0.5f;
        const D2D1_RECT_F disc = Rect(cx - 10.0f, cy - 10.0f, cx + 10.0f, cy + 10.0f);
        if (checked)
        {
            // WinUI RadioButton: selected is the accent-filled 20 DIP disc with a
            // TextOnAccent dot (12 DIP at rest, 14 DIP under the pointer, 10 DIP
            // while pressed).
            painter_.FillRound(disc, 10.0f, theme_.accent);
            painter_.Circle(D2D1::Point2F(cx, cy), pointerOver ? 7.0f : 6.0f, theme_.onAccent);
        }
        else
        {
            // Unselected: the subtle ControlAltFill disc inside the 1 DIP
            // ControlStrongStroke outline (a hair stronger under the pointer).
            painter_.FillRound(disc, 10.0f, WithAlpha(theme_.text, pointerOver ? 0.07f : 0.035f));
            painter_.StrokeRound(disc, 10.0f, theme_.checkBorder, 1.0f);
        }

        painter_.Text(i18n::T(FilterLabelKey(kFilterModes[i])), painter_.Format(14.0f, DWRITE_FONT_WEIGHT_NORMAL),
                      Rect(menu.items[i].left + 48.0f, menu.items[i].top, menu.items[i].right - 8.0f,
                           menu.items[i].bottom),
                      theme_.text);

        if (focusRingVisible_ && filterMenuFocus_ == i)
            painter_.StrokeRound(Inset(menu.items[i], 2.0f, 2.0f), 4.0f, theme_.accent, 2.0f);
    }
}

void MainWindow::OpenFilterMenu()
{
    if (!model_) return;
    filterMenuOpen_ = true;
    filterMenuFocus_ = FilterModeIndex(model_->filter);
    filterItemHot_ = -1;
    hotControl_ = 0;
    hotRow_ = -1;
    Invalidate();
    PublishAccessibility(ComputeLayout());
    a11y::NotifyFocus(FilterRadioElement(filterMenuFocus_));
    RefreshCursor();
}

void MainWindow::CloseFilterMenu()
{
    filterMenuOpen_ = false;
    filterItemHot_ = -1;
    Invalidate();
    PublishAccessibility(ComputeLayout());
    a11y::NotifyFocus(a11y::Element::FilterButton);
    RefreshCursor();
}

void MainWindow::ApplyFilter(FilterMode mode)
{
    filterMenuOpen_ = false;
    filterItemHot_ = -1;
    bool changed = false;
    if (model_ && model_->filter != mode)
    {
        model_->filter = mode;
        changed = true;
        RebuildDisplay();  // Recompute under the new filter; re-finds the focus key
        scroll_ = 0.0f;
        ClampScroll();
        DemoteHiddenFocus();
    }
    if (changed && callbacks.filterChanged) callbacks.filterChanged(mode);
    Invalidate();
    PublishAccessibility(ComputeLayout());
    a11y::NotifyFocus(a11y::Element::FilterButton);
    if (changed && focus_ == FocusTarget::Filter && model_ && model_->filter == mode)
        Announce(i18n::Tf(L"filter.announce", {i18n::T(FilterLabelKey(mode))}));
    RefreshCursor();
}

void MainWindow::DrawList(const Layout& layout)
{
    painter_.PushClip(layout.list);

    if (!model_ || model_->loading)
    {
        painter_.TextCentered(i18n::T(L"status.loading"),
                              painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL),
                              layout.list, theme_.textDim, false);
    }
    else if (entries_.empty())
    {
        std::wstring message = query_.empty() ? i18n::T(L"status.empty")
                                              : i18n::Tf(L"empty.search", {query_});
        painter_.TextCentered(message, painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL), layout.list,
                              theme_.textDim, false);
    }
    else
    {
        // Sticky group header, drawn at the band PinnedHeaderAt describes. It has
        // no fill of its own: the band is where the window's backdrop (the system
        // Mica) shows through, the same glass as the rest of the window, so the
        // rows are clipped to below it instead of being painted over.
        const PinnedHeader pin = PinnedHeaderAt(entries_, layout.list.top, scroll_);
        const float rowsTop = pin.index >= 0 ? pin.top + kHeaderHeight : layout.list.top;
        painter_.PushClip(Rect(layout.list.left, rowsTop, layout.list.right, layout.list.bottom));

        for (const Entry& entry : entries_)
        {
            float top = layout.list.top + entry.top - scroll_;
            if (top + entry.height < rowsTop) continue;
            if (top > layout.list.bottom) break;

            if (entry.header)
            {
                DrawGroupHeader(Rect(layout.list.left, top, layout.list.right, top + entry.height), entry.value,
                                false);
            }
            else
            {
                DrawRow(entry, Rect(layout.list.left, top, layout.list.right, top + entry.height), entry.value,
                        IsSelectedRow(entry.value));
            }
        }

        painter_.PopClip();

        if (pin.index >= 0)
        {
            DrawGroupHeader(Rect(layout.list.left, pin.top, layout.list.right, pin.top + kHeaderHeight),
                            entries_[pin.index].value, true);
        }
    }

    painter_.PopClip();
    DrawScrollbar(layout);
}

void MainWindow::DrawGroupHeader(const D2D1_RECT_F& rect, int group, bool sticky)
{
    if (sticky)
    {
        // No fill on purpose: the band lets the window's backdrop (the system
        // Mica, DWMSBT_MAINWINDOW) show through, exactly like the rest of the
        // window. DrawList clips the rows below the pinned header so nothing can
        // slip out underneath it.
        painter_.Line(D2D1::Point2F(rect.left, rect.bottom - 0.5f),
                      D2D1::Point2F(rect.right, rect.bottom - 0.5f), theme_.stroke);
    }

    const std::wstring title = GroupLabel(group);
    int count = (model_ && group >= 0 && group < static_cast<int>(model_->groupCounts.size()))
                    ? model_->groupCounts[group] : 0;

    // Reserve exactly what the count and the action need, so a longer
    // translation cannot run into the group title.
    IDWriteTextFormat* countFormat = painter_.Format(11.5f, DWRITE_FONT_WEIGHT_NORMAL);
    float countWidth = painter_.TextWidth(i18n::Tf(L"group.items", {std::to_wstring(count)}), countFormat, 260.0f);
    float actionWidth = 0.0f;
    if (GroupHasAction(group))
    {
        actionWidth = painter_.TextWidth(GroupActionLabel(), painter_.Format(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD), 260.0f) +
                      24.0f;
    }
    float reserve = countWidth + actionWidth + 28.0f;

    D2D1_RECT_F textRect = Rect(rect.left + kCheckLeft, rect.top, rect.right - reserve, rect.bottom);
    painter_.Text(title, painter_.Format(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD), textRect, theme_.textDim);

    D2D1_RECT_F countRect = Rect(rect.right - reserve, rect.top, rect.right - kPad, rect.bottom);
    painter_.Text(i18n::Tf(L"group.items", {std::to_wstring(count)}), countFormat, countRect, theme_.textFaint,
                  DWRITE_TEXT_ALIGNMENT_TRAILING);

    if (GroupHasAction(group))
    {
        D2D1_RECT_F action = GroupActionRect(rect, group);
        painter_.Text(GroupActionLabel(), painter_.Format(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD), action,
                      theme_.accent, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
}

std::wstring MainWindow::GroupLabel(int group) const
{
    if (!model_) return {};
    switch (model_->filter)
    {
    case FilterMode::Hidden:
        if (group == 0) return i18n::T(L"group.hidden");
        if (group == 1) return i18n::T(L"group.externalHidden");
        return i18n::T(L"group.other");
    case FilterMode::Uninstall:
        return group == 0 ? i18n::T(L"group.uninstall") : i18n::T(L"group.other");
    case FilterMode::UserScope:
        if (group == 0) return i18n::Tf(L"group.currentUser", {CurrentUserDisplayName()});
        if (group == 1) return i18n::T(L"group.allUsers");
        return i18n::T(L"group.other");
    case FilterMode::None:
    default:
        return i18n::T(L"group.shortcuts");
    }
}

const std::wstring& MainWindow::CurrentUserDisplayName() const
{
    // 全名 (display name) of the signed-in account; the SAM name is the fallback.
    static const std::wstring name = [] {
        // Borrowed administrator token: the list shows the session user's own
        // shortcuts, so label the group with that user, not the token's owner.
        if (EffectiveUser().borrowed && !EffectiveUser().userName.empty()) return EffectiveUser().userName;
        wchar_t buffer[256]{};
        ULONG size = static_cast<ULONG>(std::size(buffer));
        if (GetUserNameExW(NameDisplay, buffer, &size) && buffer[0] != L'\0') return std::wstring(buffer);
        size = static_cast<ULONG>(std::size(buffer));
        if (GetUserNameW(buffer, &size) && buffer[0] != L'\0') return std::wstring(buffer);
        return std::wstring(L"?");
    }();
    return name;
}

bool MainWindow::GroupHasAction(int group) const
{
    if (!model_ || group != 0) return false;
    // 卸载类 keeps its hide-all button and 已隐藏 gets one as well; 用户 and the
    // single 快捷方式 group have none.
    return model_->filter == FilterMode::Uninstall || model_->filter == FilterMode::Hidden;
}

bool MainWindow::GroupAllHidden(int group) const
{
    if (!model_) return false;
    bool any = false;
    for (int row = 0; row < model_->RowCount(); ++row)
    {
        if (model_->GroupOfRow(row) != group) continue;
        const ShortcutItem* item = model_->At(row);
        if (!item) continue;
        any = true;
        if (!(item->managed && item->desiredHidden)) return false;
    }
    return any;
}

const wchar_t* MainWindow::GroupActionLabel() const
{
    return GroupAllHidden(0) ? i18n::T(L"action.unhide_group") : i18n::T(L"action.hide_group");
}

std::wstring MainWindow::GroupActionAccessibleName() const
{
    const bool allHidden = GroupAllHidden(0);
    if (model_ && model_->filter == FilterMode::Hidden)
        return i18n::T(allHidden ? L"a11y.unhideHiddenGroup" : L"a11y.hideHiddenGroup");
    return i18n::T(allHidden ? L"a11y.unhideUninstallGroup" : L"a11y.hideGroup");
}

D2D1_RECT_F MainWindow::GroupActionRect(const D2D1_RECT_F& header, int group)
{
    if (!model_ || !GroupHasAction(group)) return Rect(0.0f, 0.0f, 0.0f, 0.0f);
    int count = group < static_cast<int>(model_->groupCounts.size()) ? model_->groupCounts[group] : 0;
    float countWidth = painter_.TextWidth(i18n::Tf(L"group.items", {std::to_wstring(count)}),
                                          painter_.Format(11.5f, DWRITE_FONT_WEIGHT_NORMAL), 240.0f);
    const wchar_t* label = GroupActionLabel();
    float labelWidth = painter_.TextWidth(label, painter_.Format(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD), 240.0f);
    float right = header.right - kPad - countWidth - 18.0f;
    return Rect(right - labelWidth - 24.0f, header.top + 4.0f, right, header.bottom - 4.0f);
}

MainWindow::PinnedHeader MainWindow::PinnedHeaderAt(const std::vector<Entry>& entries, float listTop,
                                                    float scroll)
{
    PinnedHeader pin;

    // The header whose content position is at or above the scroll offset is the
    // candidate; it is pinned only once its natural position is strictly above the
    // top of the list. The half-pixel tolerance keeps it from flickering when the
    // two are equal.
    int index = -1;
    for (int i = 0; i < static_cast<int>(entries.size()); ++i)
    {
        if (!entries[i].header) continue;
        if (entries[i].top <= scroll) index = i;
        else break;
    }
    if (index < 0 || entries[index].top >= scroll - 0.5f) return pin;

    float top = listTop;
    // The next header, as it reaches the top, pushes this one out of the way.
    for (int i = index + 1; i < static_cast<int>(entries.size()); ++i)
    {
        if (!entries[i].header) continue;
        const float nextTop = listTop + entries[i].top - scroll;
        if (nextTop < top + kHeaderHeight) top = nextTop - kHeaderHeight;
        break;
    }

    pin.index = index;
    pin.top = top;
    return pin;
}

float MainWindow::PinnedHeaderHeightAt(const std::vector<Entry>& entries, float listTop, float scroll)
{
    const PinnedHeader pin = PinnedHeaderAt(entries, listTop, scroll);
    if (pin.index < 0) return 0.0f;
    // While the next header pushes it out, the band hangs above the list top and
    // covers less than its full height. What covers the list is what is below it.
    return std::max(0.0f, pin.top + kHeaderHeight - listTop);
}

int MainWindow::HeaderGroupAtPoint(float y, D2D1_RECT_F* headerRect) const
{
    if (!model_ || entries_.empty()) return -1;
    Layout layout = ComputeLayout();
    if (y < layout.list.top || y > layout.list.bottom) return -1;

    // A sticky header is painted at the top of the list, not at its scrolled
    // position, so it has to be matched first. PinnedHeaderAt is the same
    // computation DrawList draws from.
    const PinnedHeader pin = PinnedHeaderAt(entries_, layout.list.top, scroll_);
    if (pin.index >= 0 && y >= pin.top && y < pin.top + kHeaderHeight)
    {
        if (headerRect)
            *headerRect = Rect(layout.list.left, pin.top, layout.list.right, pin.top + kHeaderHeight);
        return entries_[pin.index].value;
    }

    float contentY = y - layout.list.top + scroll_;
    for (const Entry& entry : entries_)
    {
        if (!entry.header) continue;
        if (contentY >= entry.top && contentY < entry.top + entry.height)
        {
            if (headerRect)
            {
                float top = layout.list.top + entry.top - scroll_;
                *headerRect = Rect(layout.list.left, top, layout.list.right, top + entry.height);
            }
            return entry.value;
        }
    }
    return -1;
}

void MainWindow::DrawRow(const Entry& entry, const D2D1_RECT_F& rect, int rowIndex, bool selected)
{
    if (!model_) return;
    (void)entry;
    const ShortcutItem* item = model_->At(rowIndex);
    if (!item) return;

    bool hot = rowIndex == hotRow_;
    if (selected)
    {
        painter_.FillRound(Inset(rect, 12.0f, 2.0f), 4.0f, theme_.pressed);
    }
    else if (hot)
    {
        painter_.FillRound(Inset(rect, 12.0f, 2.0f), 4.0f, theme_.hover);
    }

    bool checked = item->managed && item->desiredHidden;
    float centerY = rect.top + (rect.bottom - rect.top) * 0.5f;
    const D2D1_RECT_F check = CheckboxRect(rect);

    if (checked)
    {
        painter_.FillRound(check, 4.0f, theme_.accent);
        painter_.Text(kIconCheck, painter_.IconFormat(11.0f),
                      Rect(check.left, check.top, check.right, check.bottom), theme_.onAccent,
                      DWRITE_TEXT_ALIGNMENT_CENTER, false);
    }
    else
    {
        painter_.StrokeRound(check, 4.0f, hot ? theme_.strokeStrong : theme_.checkBorder, 1.0f);
    }

    D2D1_RECT_F iconRect = Rect(kIconLeft, centerY - 10.0f, kIconLeft + 20.0f, centerY + 10.0f);
    if (ID2D1Bitmap* icon = IconFor(item->path, 20))
    {
        if (painter_.Target()) painter_.Target()->DrawBitmap(icon, iconRect, 0.95f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    else
    {
        painter_.FillRound(iconRect, 4.0f, theme_.badge);
    }

    float rightLimit = rect.right - kPad;
    if (!item->managed && item->hiddenOnDisk)
    {
        std::wstring label = i18n::T(L"badge.external");
        IDWriteTextFormat* badgeFormat = painter_.Format(10.0f, DWRITE_FONT_WEIGHT_NORMAL);
        float badgeWidth = painter_.TextWidth(label, badgeFormat, 240.0f) + 16.0f;
        D2D1_RECT_F badge = Rect(rightLimit - badgeWidth, centerY - 10.0f, rightLimit, centerY + 10.0f);
        painter_.FillRound(badge, 10.0f, theme_.badge);
        painter_.Text(label, badgeFormat, badge, theme_.textDim, DWRITE_TEXT_ALIGNMENT_CENTER);
        rightLimit = badge.left - 8.0f;
    }

    IDWriteTextFormat* titleFormat = painter_.Format(14.0f, DWRITE_FONT_WEIGHT_NORMAL);
    IDWriteTextFormat* allUsersFormat = painter_.IconFormat(14.0f);
    const bool allUsers = item->scope == ShortcutScope::Machine;
    const float allUsersWidth = allUsers ? painter_.TextWidth(kIconAllUsers, allUsersFormat, 64.0f) : 0.0f;
    float titleRight = rightLimit;
    if (allUsers) titleRight = std::max(kTextLeft, rightLimit - (allUsersWidth + kAllUsersIconGap));
    D2D1_RECT_F nameRect = Rect(kTextLeft, rect.top + 5.0f, titleRight, rect.top + 27.0f);
    painter_.Text(item->displayName, titleFormat, nameRect, theme_.text);
    if (allUsers)
    {
        // Same font size and the same title rectangle as the text, then a 1 DIP
        // optical correction because the icon font's baseline sits slightly high
        // against Segoe UI Variable Text. Reserve room so long titles trim first.
        const float titleWidth =
            std::min(painter_.TextWidth(item->displayName, titleFormat, 8192.0f), nameRect.right - nameRect.left);
        const D2D1_RECT_F marker =
            Rect(nameRect.left + titleWidth + kAllUsersIconGap, nameRect.top + kAllUsersIconDownshift,
                 nameRect.left + titleWidth + kAllUsersIconGap + allUsersWidth,
                 nameRect.bottom + kAllUsersIconDownshift);
        painter_.Text(kIconAllUsers, allUsersFormat, marker, theme_.textDim);
    }

    D2D1_RECT_F subRect = Rect(kTextLeft, rect.top + 27.0f, rightLimit, rect.top + 45.0f);
    painter_.Text(item->target, painter_.Format(11.0f, DWRITE_FONT_WEIGHT_NORMAL), subRect, theme_.textFaint);
}

void MainWindow::DrawFooter(const Layout& layout)
{
    painter_.Line(D2D1::Point2F(0.0f, layout.footer.top),
                  D2D1::Point2F(static_cast<float>(clientWidth_) / scale_, layout.footer.top), theme_.stroke);

    std::wstring status;
    if (!model_ || model_->loading)
    {
        status = i18n::T(L"status.loading");
    }
    else if (selectedKeys_.size() > 1)
    {
        status = i18n::Tf(L"status.selected", {std::to_wstring(selectedKeys_.size())});
    }
    else if (selectedKeys_.size() == 1)
    {
        // Name what is selected, not what has the focus. After a Ctrl+click takes
        // a row out of the selection the focus sits on that removed row while
        // another row is the one (single) selected row; focusRow_ would name the
        // row just clicked (stuck on the previous item).
        for (int row = 0; row < model_->RowCount(); ++row)
        {
            if (!IsSelectedRow(row)) continue;
            status = model_->At(row)->path;
            break;
        }
        if (status.empty() && focusRow_ >= 0 && model_->At(focusRow_))
            status = model_->At(focusRow_)->path;
    }
    else if (focusRow_ >= 0 && model_->At(focusRow_))
    {
        status = model_->At(focusRow_)->path;
    }
    else
    {
        // The "hidden elsewhere" tail (and its middle dot) is only there when
        // there are such shortcuts; with none the summary is the two-part one.
        if (model_->externalHiddenCount > 0)
            status = i18n::Tf(L"status.summary", {std::to_wstring(model_->items.size()),
                                                  std::to_wstring(model_->managedCount),
                                                  std::to_wstring(model_->externalHiddenCount)});
        else
            status = i18n::Tf(L"status.summaryNoExternal", {std::to_wstring(model_->items.size()),
                                                            std::to_wstring(model_->managedCount)});
    }

    const bool multiSelect = HasSelectionCheck();
    // With the checkbox there, the text starts at the icon column (kIconLeft) —
    // the same 16 DIP after the box's right edge as on a list row (box 28..48,
    // next column at 64). Without the box the status keeps kPad.
    D2D1_RECT_F statusRect = Rect(multiSelect ? kIconLeft : kPad, layout.footer.top,
                                  layout.autostartLabel.left - 24.0f, layout.footer.bottom);
    if (multiSelect)
    {
        // The tri-state checkbox beside "N selected": checked when every selected
        // row is hidden, empty when none is, a dash when they differ.
        int hiddenCount = 0;
        int selectedCount = 0;
        for (int row = 0; row < model_->RowCount(); ++row)
        {
            const ShortcutItem* item = model_->At(row);
            if (!item || selectedKeys_.count(item->key) == 0) continue;
            ++selectedCount;
            if (item->managed && item->desiredHidden) ++hiddenCount;
        }
        const D2D1_RECT_F check = layout.footerCheck;
        if (hiddenCount == selectedCount)
        {
            painter_.FillRound(check, 4.0f, theme_.accent);
            painter_.Text(kIconCheck, painter_.IconFormat(11.0f), check, theme_.onAccent,
                          DWRITE_TEXT_ALIGNMENT_CENTER, false);
        }
        else if (hiddenCount == 0)
        {
            painter_.StrokeRound(check, 4.0f, theme_.checkBorder, 1.0f);
        }
        else
        {
            painter_.FillRound(check, 4.0f, theme_.accent);
            // WinUI's indeterminate CheckBox: the same icon font and size as the
            // check mark, the Remove glyph (a centred dash) instead of a check.
            painter_.Text(kIconMinus, painter_.IconFormat(11.0f), check, theme_.onAccent,
                          DWRITE_TEXT_ALIGNMENT_CENTER, false);
        }
    }
    painter_.Text(status, painter_.Format(11.5f, DWRITE_FONT_WEIGHT_NORMAL), statusRect, theme_.textDim);

    // Language button.
    painter_.FillRound(layout.language, kRadius, theme_.controlFill);
    painter_.StrokeRound(layout.language, kRadius, theme_.controlBorder, 0.0f);

    D2D1_RECT_F globeRect = Rect(layout.language.left + 10.0f, layout.language.top,
                                 layout.language.left + 26.0f, layout.language.bottom);
    painter_.Text(kIconGlobe, painter_.IconFormat(13.0f), globeRect, theme_.textDim,
                  DWRITE_TEXT_ALIGNMENT_CENTER, false);

    std::wstring langName;
    for (const auto& lang : i18n::Available())
    {
        if (EqualsI(lang.code, i18n::CurrentCode())) langName = lang.nativeName;
    }
    if (langName.empty()) langName = i18n::CurrentCode();

    D2D1_RECT_F langText = Rect(layout.language.left + 30.0f, layout.language.top, layout.language.right - 16.0f,
                                layout.language.bottom);
    painter_.Text(langName, painter_.Format(12.0f, DWRITE_FONT_WEIGHT_NORMAL), langText, theme_.text);

    painter_.Text(L"\uE70D", painter_.IconFormat(8.0f),
                  Rect(layout.language.right - 18.0f, layout.language.top, layout.language.right - 8.0f,
                       layout.language.bottom),
                  theme_.textDim, DWRITE_TEXT_ALIGNMENT_CENTER, false);

    // Autostart combo, styled like the language picker.
    painter_.Text(i18n::T(L"toggle.autostart"), painter_.Format(12.0f, DWRITE_FONT_WEIGHT_NORMAL),
                  layout.autostartLabel, theme_.textDim, DWRITE_TEXT_ALIGNMENT_TRAILING);

    const D2D1_RECT_F& combo = layout.autostartCombo;
    painter_.FillRound(combo, kRadius, hotControl_ == 4 ? theme_.hover : theme_.controlFill);
    painter_.StrokeRound(combo, kRadius, theme_.controlBorder, 0.0f);
    painter_.Text(ModeLabel(autostart_), painter_.Format(12.0f, DWRITE_FONT_WEIGHT_NORMAL),
                  Rect(combo.left + 12.0f, combo.top, combo.right - 22.0f, combo.bottom), theme_.text);
    painter_.Text(L"\uE70D", painter_.IconFormat(8.0f),
                  Rect(combo.right - 20.0f, combo.top, combo.right - 8.0f, combo.bottom), theme_.textDim,
                  DWRITE_TEXT_ALIGNMENT_CENTER, false);
}

void MainWindow::DrawScrollbar(const Layout& layout)
{
    if (!model_ || model_->loading) return;
    float viewHeight = layout.list.bottom - layout.list.top;
    if (contentHeightCache_ <= viewHeight + 1.0f) return;

    float trackHeight = layout.scrollbar.bottom - layout.scrollbar.top;
    float thumbHeight = std::max(32.0f, trackHeight * (viewHeight / contentHeightCache_));
    float maxScroll = std::max(1.0f, contentHeightCache_ - viewHeight);
    float ratio = ClampF(scroll_ / maxScroll, 0.0f, 1.0f);
    float thumbTop = layout.scrollbar.top + ratio * (trackHeight - thumbHeight);
    float width = layout.scrollbar.right - layout.scrollbar.left;
    D2D1_RECT_F thumb = Rect(layout.scrollbar.left + 2.0f, thumbTop, layout.scrollbar.left + 2.0f + 6.0f,
                             thumbTop + thumbHeight);
    painter_.FillRound(thumb, 3.0f, WithAlpha(theme_.textDim, 0.45f));
    (void)width;
}

void MainWindow::DrawToast(const Layout& layout)
{
    const D2D1_RECT_F& toast = layout.toast;

    // A Fluent InfoBar-like card: a neutral surface that follows the theme, a 1 DIP
    // stroke and a soft shadow — not the always-dark Material snackbar. The shadow
    // is the filter flyout's.
    painter_.FillRound(Rect(toast.left + 2.0f, toast.top + 5.0f, toast.right - 2.0f, toast.bottom + 6.0f), 10.0f,
                       D2D1_COLOR_F{0.0f, 0.0f, 0.0f, 0.16f});
    painter_.FillRound(toast, 8.0f, theme_.dialogBg);
    painter_.StrokeRound(toast, 8.0f, theme_.dialogStroke, 1.0f);

    // Severity disc: a 20 DIP filled circle with the glyph WinUI's InfoBar uses for
    // it — Segoe Fluent Icons F13F / F13E / F13D: ring-less i, check and error X.
    // (The E946 Info and E783 ErrorBadge glyphs draw their own ring, which doubled
    // the disc.)
    D2D1_COLOR_F discColor = theme_.accent;
    const wchar_t* glyph = kIconToastInfo;
    if (toastSeverity_ == ToastSeverity::Success)
    {
        discColor = theme_.success;
        glyph = kIconToastCheck;
    }
    else if (toastSeverity_ == ToastSeverity::Error)
    {
        discColor = theme_.critical;
        glyph = kIconToastError;
    }
    const float centerY = (toast.top + toast.bottom) * 0.5f;
    const float discLeft = toast.left + 16.0f;
    const D2D1_RECT_F disc = Rect(discLeft, centerY - 10.0f, discLeft + 20.0f, centerY + 10.0f);
    painter_.FillRound(disc, 10.0f, discColor);
    // The InfoBar glyphs are small for their em box: at the InfoBar's own 16 DIP the
    // ink was only ~7x5 px in the 20 DIP disc. 22 DIP fills it. With the ink
    // geometrically centred (a +1 DIP right nudge) it still read slightly low-right,
    // so it is nudged 0.5 DIP left and 0.35 DIP up from the centred position (the
    // error X measured a 1 px smaller gap above than below at 125%; all three glyphs
    // use the same offset).
    painter_.Text(glyph, painter_.IconFormat(22.0f),
                  Rect(disc.left + 0.5f, disc.top - 0.35f, disc.right + 0.5f, disc.bottom - 0.35f), theme_.onAccent,
                  DWRITE_TEXT_ALIGNMENT_CENTER, false);

    const float textLeft = disc.right + 12.0f;
    const float textRight = toastUndoable_ ? layout.toastUndo.left - 8.0f : layout.toastClose.left - 8.0f;
    painter_.Text(toastText_, painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL),
                  Rect(textLeft, toast.top, textRight, toast.bottom), theme_.text);

    if (toastUndoable_)
    {
        if (toastHot_ == 1) painter_.FillRound(layout.toastUndo, 4.0f, theme_.hover);
        painter_.Text(i18n::T(L"toast.undo"), painter_.Format(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD),
                      layout.toastUndo, theme_.accent, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // The InfoBar close button: a 32 DIP square with the standard hover fill.
    if (toastHot_ == 2) painter_.FillRound(layout.toastClose, 4.0f, theme_.hover);
    painter_.Text(kIconClear, painter_.IconFormat(10.0f), layout.toastClose, theme_.textDim,
                  DWRITE_TEXT_ALIGNMENT_CENTER, false);
}

ID2D1Bitmap* MainWindow::IconFor(const std::wstring& path, int size)
{
    auto it = icons_.find(path);
    if (it != icons_.end()) return it->second.Get();

    // Off-screen rendering has no worker; extract inline so screenshots keep
    // their icons.
    if (!gfx_.dc && painter_.Target() && wic_)
    {
        ComPtr<ID2D1Bitmap> bitmap;
        SHFILEINFOW info{};
        if (SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) && info.hIcon)
        {
            ComPtr<IWICBitmap> source;
            if (SUCCEEDED(wic_->CreateBitmapFromHICON(info.hIcon, source.GetAddressOf())))
            {
                ComPtr<IWICFormatConverter> converter;
                if (SUCCEEDED(wic_->CreateFormatConverter(converter.GetAddressOf())) &&
                    SUCCEEDED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
                                                    WICBitmapDitherTypeNone, nullptr, 0.0,
                                                    WICBitmapPaletteTypeCustom)))
                {
                    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    painter_.Target()->CreateBitmapFromWicBitmap(converter.Get(), &props, bitmap.GetAddressOf());
                }
            }
            DestroyIcon(info.hIcon);
        }
        auto inserted = icons_.emplace(path, std::move(bitmap));
        (void)size;
        return inserted.first->second.Get();
    }

    {
        std::lock_guard<std::mutex> guard(iconMutex_);
        if (iconRequested_.insert(path).second) iconQueue_.push_back(path);
    }
    // Remember what this frame actually needs. Once the frame is drawn the queue
    // is reordered to serve these first; everything else waits behind them.
    if (std::find(iconWanted_.begin(), iconWanted_.end(), path) == iconWanted_.end())
        iconWanted_.push_back(path);
    iconCv_.notify_all();
    return nullptr;
}

void MainWindow::PrioritizeVisibleIcons()
{
    if (iconWanted_.empty()) return;
    {
        std::lock_guard<std::mutex> guard(iconMutex_);
        // Move this frame's icons to the front, keeping their order on screen
        // (top first): walking the list backwards and pushing each to the front.
        // An icon that is no longer queued is either done already or is the one
        // the worker is on right now; either way there is nothing to move.
        for (auto it = iconWanted_.rbegin(); it != iconWanted_.rend(); ++it)
        {
            const auto found = std::find(iconQueue_.begin(), iconQueue_.end(), *it);
            if (found == iconQueue_.end()) continue;
            std::wstring moved = std::move(*found);
            iconQueue_.erase(found);
            iconQueue_.push_front(std::move(moved));
        }
    }
    iconCv_.notify_all();
    iconWanted_.clear();
}

void MainWindow::StartIconWorker()
{
    if (!iconThreads_.empty()) return;
    iconThreads_.reserve(kIconWorkers);
    for (int i = 0; i < kIconWorkers; ++i)
        iconThreads_.emplace_back([this]() { IconWorkerMain(); });
}

void MainWindow::StopIconWorker()
{
    {
        std::lock_guard<std::mutex> guard(iconMutex_);
        iconStop_ = true;
    }
    iconCv_.notify_all();
    for (std::thread& thread : iconThreads_)
        if (thread.joinable()) thread.join();
    iconThreads_.clear();
}

void MainWindow::IconWorkerMain()
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    ComPtr<IWICImagingFactory> wic;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf()));

    // Exactly one worker makes the first shell call; the others wait here until
    // it completes. Calling this on the UI thread instead would block the window
    // behind a cold shell cache.
    std::call_once(iconWarmOnce_, WarmShellIconProvider);

    for (;;)
    {
        std::wstring path;
        {
            std::unique_lock<std::mutex> lock(iconMutex_);
            iconCv_.wait(lock, [this]() { return iconStop_ || !iconQueue_.empty(); });
            if (iconStop_) break;
            path = std::move(iconQueue_.front());
            iconQueue_.pop_front();
        }

        SHFILEINFOW info{};
        const BOOL gotIcon =
            wic && SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) && info.hIcon;
        bool delivered = false;
        if (gotIcon)
        {
            ComPtr<IWICBitmap> source;
            if (SUCCEEDED(wic->CreateBitmapFromHICON(info.hIcon, source.GetAddressOf())))
            {
                ComPtr<IWICFormatConverter> converter;
                if (SUCCEEDED(wic->CreateFormatConverter(converter.GetAddressOf())) &&
                    SUCCEEDED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
                                                    WICBitmapDitherTypeNone, nullptr, 0.0,
                                                    WICBitmapPaletteTypeCustom)))
                {
                    ComPtr<IWICBitmap> converted;
                    if (SUCCEEDED(wic->CreateBitmapFromSource(converter.Get(), WICBitmapCacheOnLoad,
                                                              converted.GetAddressOf())))
                    {
                        std::lock_guard<std::mutex> guard(iconMutex_);
                        iconReady_.emplace_back(path, std::move(converted));
                        iconFailed_.erase(path);
                        delivered = true;
                    }
                }
            }
            DestroyIcon(info.hIcon);
        }

        if (!delivered)
        {
            // Still a safety net for a transient shell or WIC failure (the known
            // first-call race is warmed up above). iconRequested_ keeps the path
            // out of new requests, so a path that is not requeued would stay
            // blank for the rest of the process.
            int attempts = 0;
            {
                std::lock_guard<std::mutex> guard(iconMutex_);
                attempts = ++iconFailed_[path];
                if (attempts <= kIconRetries) iconQueue_.push_front(path);
            }
            LogLineF(L"icon: failed to load %s (attempt %d, %s)", path.c_str(), attempts,
                     attempts <= kIconRetries ? L"retrying" : L"giving up");
        }

        if (hwnd_) PostMessageW(hwnd_, WM_APP_ICON_READY, 0, 0);
    }

    CoUninitialize();
}

void MainWindow::DrainReadyIcons()
{
    std::vector<std::pair<std::wstring, ComPtr<IWICBitmap>>> ready;
    {
        std::lock_guard<std::mutex> guard(iconMutex_);
        ready.swap(iconReady_);
    }
    if (!gfx_.dc || ready.empty()) return;

    for (auto& entry : ready)
    {
        if (icons_.count(entry.first)) continue;
        ComPtr<ID2D1Bitmap> bitmap;
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(gfx_.dc->CreateBitmapFromWicBitmap(entry.second.Get(), &props, bitmap.GetAddressOf())))
            icons_[entry.first] = std::move(bitmap);
    }
    Invalidate();
}

void MainWindow::RefreshCursor(bool fromSetCursor)
{
    if (!hwnd_) return;
    // A state change (query edit, overlay transition) refreshes the cursor in
    // place only while this window is the active one. A background update must
    // not replace the cursor another application is showing; WM_SETCURSOR itself
    // always answers for this window.
    if (!fromSetCursor && GetForegroundWindow() != hwnd_ && GetCapture() != hwnd_) return;

    // Modal overlays own the whole client, so nothing underneath them may show
    // an edit cursor. Otherwise the editable part of the search field asks for
    // the I-beam; its clear button and every other control keep the arrow.
    // selecting_ keeps the beam while a drag that began in the field wanders
    // outside it.
    bool beam = false;
    if (!aboutOpen_ && !filterMenuOpen_)
    {
        if (selecting_)
        {
            beam = true;
        }
        else
        {
            POINT pt{};
            if (GetCursorPos(&pt))
            {
                ScreenToClient(hwnd_, &pt);
                const float fx = static_cast<float>(pt.x) / scale_;
                const float fy = static_cast<float>(pt.y) / scale_;
                const Layout layout = ComputeLayout();
                const bool onClear = !query_.empty() && fx > layout.search.right - kSearchClearHitWidth;
                if (ContainsPoint(layout.search, fx, fy) && !onClear)
                    beam = true;
            }
        }
    }
    SetCursor(LoadCursorW(nullptr, beam ? IDC_IBEAM : IDC_ARROW));
}

void MainWindow::OnMouseMove(int x, int y)
{
    if (!trackingMouse_)
    {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&track);
        trackingMouse_ = true;
    }

    if (draggingThumb_)
    {
        Layout layout = ComputeLayout();
        float viewHeight = layout.list.bottom - layout.list.top;
        float trackHeight = layout.scrollbar.bottom - layout.scrollbar.top;
        float thumbHeight = std::max(32.0f, trackHeight * (viewHeight / std::max(1.0f, contentHeightCache_)));
        float travel = trackHeight - thumbHeight;
        if (travel > 0.0f)
        {
            float delta = (static_cast<float>(y) / scale_ - dragStartY_) / travel;
            float maxScroll = std::max(0.0f, contentHeightCache_ - viewHeight);
            ScrollTo(dragStartScroll_ + delta * maxScroll);
        }
        return;
    }

    float fx = static_cast<float>(x) / scale_;
    float fy = static_cast<float>(y) / scale_;
    Layout layout = ComputeLayout();
    if (aboutOpen_)
    {
        int control = 0;
        if (ContainsPoint(layout.dialogOk, fx, fy)) control = 7;
        else if (ContainsPoint(AboutLinkRect(layout), fx, fy)) control = 8;
        if (control != hotControl_ || hotRow_ != -1)
        {
            hotControl_ = control;
            hotRow_ = -1;
            Invalidate();
        }
        return;
    }

    if (filterMenuOpen_)
    {
        const FilterMenuGeometry menu = ComputeFilterMenu();
        int item = -1;
        for (int i = 0; i < kFilterOptionCount; ++i)
            if (ContainsPoint(menu.items[i], fx, fy)) item = i;
        if (item != filterItemHot_ || hotRow_ != -1 || hotControl_ != 0)
        {
            filterItemHot_ = item;
            hotRow_ = -1;
            hotControl_ = 0;
            Invalidate();
        }
        return;
    }

    if (selecting_)
    {
        caret_ = CaretFromX(fx, layout);
        Invalidate();
        return;
    }

    // The toast is on top of the list: its Undo / close buttons have their own
    // hover state (the row hover underneath keeps working as before).
    if (toastVisible_)
    {
        int toastHot = 0;
        if (toastUndoable_ && ContainsPoint(layout.toastUndo, fx, fy)) toastHot = 1;
        else if (ContainsPoint(layout.toastClose, fx, fy)) toastHot = 2;
        if (toastHot != toastHot_)
        {
            toastHot_ = toastHot;
            Invalidate();
        }
    }

    D2D1_RECT_F hoverBand{};
    // A row hidden under a pinned header is not hovered: it is not there.
    int row = (HeaderGroupAtPoint(fy, &hoverBand) >= 0) ? -1 : RowAtPoint(fy, nullptr);
    int control = 0;
    if (row < 0)
    {
        if (ContainsPoint(layout.rescan, fx, fy)) control = 1;
        else if (ContainsPoint(layout.restoreAll, fx, fy)) control = 2;
        else if (ContainsPoint(layout.language, fx, fy)) control = 3;
        else if (ContainsPoint(layout.autostartCombo, fx, fy) || ContainsPoint(layout.autostartLabel, fx, fy)) control = 4;
        else if (ContainsPoint(layout.search, fx, fy)) control = 5;
        else if (ContainsPoint(layout.aboutButton, fx, fy)) control = 6;
        else if (ContainsPoint(layout.filterButton, fx, fy)) control = 9;
    }
    if (row != hotRow_ || control != hotControl_)
    {
        hotRow_ = row;
        hotControl_ = control;
        Invalidate();
    }
}

int MainWindow::RowAtPoint(float y, float* rowTop) const
{
    if (!model_ || entries_.empty()) return -1;
    Layout layout = ComputeLayout();
    if (y < layout.list.top || y > layout.list.bottom) return -1;
    float contentY = y - layout.list.top + scroll_;
    for (const Entry& entry : entries_)
    {
        if (contentY >= entry.top && contentY < entry.top + entry.height)
        {
            if (rowTop) *rowTop = entry.top;
            return entry.header ? -1 : entry.value;
        }
    }
    return -1;
}

D2D1_RECT_F MainWindow::CheckboxRect(const D2D1_RECT_F& row) const
{
    const float centerY = row.top + (row.bottom - row.top) * 0.5f;
    return Rect(kCheckLeft, centerY - kCheckSize * 0.5f, kCheckLeft + kCheckSize, centerY + kCheckSize * 0.5f);
}

bool MainWindow::PointOnCheckbox(int row, float x, float y) const
{
    const Layout layout = ComputeLayout();
    for (const Entry& entry : entries_)
    {
        if (entry.header || entry.value != row) continue;
        const float top = layout.list.top + entry.top - scroll_;
        const D2D1_RECT_F check = CheckboxRect(Rect(layout.list.left, top, layout.list.right, top + entry.height));
        return ContainsPoint(Inset(check, -kCheckHitPad, -kCheckHitPad), x, y);
    }
    return false;
}

void MainWindow::ToggleRow(int row)
{
    if (!model_ || row < 0 || row >= static_cast<int>(model_->rows.size())) return;
    const ShortcutItem* item = model_->At(row);
    if (!item) return;
    const bool hide = !(item->managed && item->desiredHidden);
    if (callbacks.toggleItem) callbacks.toggleItem(model_->rows[row], hide);
}

std::wstring MainWindow::RowKey(int row) const
{
    const ShortcutItem* item = model_ ? model_->At(row) : nullptr;
    return item ? item->key : std::wstring();
}

int MainWindow::RowForKey(const std::wstring& key) const
{
    if (!model_ || key.empty()) return -1;
    for (int row = 0; row < model_->RowCount(); ++row)
    {
        const ShortcutItem* item = model_->At(row);
        if (item && item->key == key) return row;
    }
    return -1;
}

bool MainWindow::IsSelectedRow(int row) const
{
    const ShortcutItem* item = model_ ? model_->At(row) : nullptr;
    return item && selectedKeys_.count(item->key) != 0;
}

void MainWindow::SelectOnlyRow(int row)
{
    const bool wasSelected = IsSelectedRow(row);
    selectedKeys_.clear();
    anchorKey_.clear();
    const std::wstring key = RowKey(row);
    if (!key.empty())
    {
        selectedKeys_.insert(key);
        anchorKey_ = key;
    }
    if (!wasSelected)
    {
        // The row went from not selected to selected: IsSelected is snapshot
        // state, so republish before telling UIA clients it flipped.
        PublishAccessibility(ComputeLayout());
        a11y::NotifySelectionItem(false, true);
    }
}

void MainWindow::AfterRangeSelection(bool wasFocusSelected)
{
    const bool nowFocusSelected = focusRow_ >= 0 && IsSelectedRow(focusRow_);
    if (wasFocusSelected != nowFocusSelected && focusRow_ >= 0)
    {
        PublishAccessibility(ComputeLayout());
        a11y::NotifySelectionItem(wasFocusSelected, nowFocusSelected);
    }
    Announce(i18n::Tf(L"a11y.announce.selectedCount", {std::to_wstring(selectedKeys_.size())}));
}

void MainWindow::ExtendSelectionTo(int row)
{
    const bool wasFocusSelected = focusRow_ >= 0 && IsSelectedRow(focusRow_);
    int anchorRow = RowForKey(anchorKey_);
    if (anchorRow < 0)
    {
        // No anchor any more (Esc, or the filtered-out row): the range starts here.
        anchorRow = row;
        anchorKey_ = RowKey(row);
    }
    const int first = std::min(anchorRow, row);
    const int last = std::max(anchorRow, row);
    selectedKeys_.clear();
    for (int r = first; r <= last; ++r) selectedKeys_.insert(RowKey(r));
    AfterRangeSelection(wasFocusSelected);
}

void MainWindow::AddSelectionRangeTo(int row)
{
    const bool wasFocusSelected = focusRow_ >= 0 && IsSelectedRow(focusRow_);
    int anchorRow = RowForKey(anchorKey_);
    if (anchorRow < 0)
    {
        anchorRow = row;
        anchorKey_ = RowKey(row);
    }
    const int first = std::min(anchorRow, row);
    const int last = std::max(anchorRow, row);
    for (int r = first; r <= last; ++r) selectedKeys_.insert(RowKey(r));
    AfterRangeSelection(wasFocusSelected);
}

void MainWindow::ToggleSelectionOfRow(int row)
{
    const std::wstring key = RowKey(row);
    if (key.empty()) return;
    const bool wasSelected = selectedKeys_.count(key) != 0;
    if (!selectedKeys_.erase(key)) selectedKeys_.insert(key);
    anchorKey_ = key;  // the anchor follows the last Ctrl gesture
    NormalizeAnchor();

    // The state word always travels with the item, single selection or not.
    if (const ShortcutItem* item = model_->At(row))
    {
        const std::wstring count = std::to_wstring(selectedKeys_.size());
        Announce(i18n::Tf(wasSelected ? L"a11y.announce.deselectedOne" : L"a11y.announce.selectedOne",
                          {item->displayName, StateWord(*item), count}));
    }
    if (focusRow_ == row)
    {
        PublishAccessibility(ComputeLayout());
        a11y::NotifySelectionItem(wasSelected, !wasSelected);
    }
}

void MainWindow::NormalizeAnchor()
{
    // With exactly one row selected the anchor is that row: the next Shift range
    // must start from the row the user sees selected, not from a row that a
    // Ctrl+click (or Ctrl+Space) just took out of the selection.
    if (selectedKeys_.size() == 1) anchorKey_ = *selectedKeys_.begin();
}

void MainWindow::SelectAllRows()
{
    const bool wasFocusSelected = focusRow_ >= 0 && IsSelectedRow(focusRow_);
    selectedKeys_.clear();
    if (!model_) return;
    for (int row = 0; row < model_->RowCount(); ++row) selectedKeys_.insert(RowKey(row));
    // Ctrl+A after Esc has no focused row: adopt row 0 so the anchor (and the
    // next Shift range) starts from something the user can see.
    if (focusRow_ < 0 && model_->RowCount() > 0) focusRow_ = 0;
    if (anchorKey_.empty() && focusRow_ >= 0) anchorKey_ = RowKey(focusRow_);
    Announce(i18n::Tf(L"a11y.announce.selectedAll", {std::to_wstring(selectedKeys_.size())}));
    if (!wasFocusSelected && focusRow_ >= 0)
    {
        PublishAccessibility(ComputeLayout());
        a11y::NotifySelectionItem(false, true);
    }
}

void MainWindow::ClearSelectionState()
{
    const bool hadSelection = !selectedKeys_.empty();
    const bool wasFocusSelected = focusRow_ >= 0 && IsSelectedRow(focusRow_);
    selectedKeys_.clear();
    anchorKey_.clear();
    if (wasFocusSelected && focusRow_ >= 0)
    {
        PublishAccessibility(ComputeLayout());
        a11y::NotifySelectionItem(true, false);
    }
    if (hadSelection) Announce(i18n::T(L"a11y.announce.selectionCleared"));
}

void MainWindow::OnSelectionAction(int action)
{
    // SelectionItemPattern's Select / AddToSelection / RemoveFromSelection on the
    // focused ListRow. It runs the same helpers as Ctrl+Space / Ctrl+click.
    if (!model_ || focus_ != FocusTarget::List) return;
    if (focusRow_ < 0 || !model_->At(focusRow_)) return;
    switch (static_cast<a11y::SelectionAction>(action))
    {
    case a11y::SelectionAction::Select:
        SelectOnlyRow(focusRow_);
        break;
    case a11y::SelectionAction::Add:
        if (!IsSelectedRow(focusRow_)) ToggleSelectionOfRow(focusRow_);
        break;
    case a11y::SelectionAction::Remove:
        if (IsSelectedRow(focusRow_)) ToggleSelectionOfRow(focusRow_);
        break;
    default:
        return;
    }
    Invalidate();
}

void MainWindow::SyncSelection()
{
    // Called after every rebuild: a rescan or a search filter may have removed
    // rows, and a key that is gone must not come back to life if it reappears.
    std::set<std::wstring> alive;
    if (model_)
        for (int row = 0; row < model_->RowCount(); ++row) alive.insert(RowKey(row));
    for (auto it = selectedKeys_.begin(); it != selectedKeys_.end();)
        it = alive.count(*it) ? std::next(it) : selectedKeys_.erase(it);
    if (!anchorKey_.empty() && alive.count(anchorKey_) == 0) anchorKey_.clear();
    // The footer checkbox is gone once fewer than two rows are selected; do not
    // leave the keyboard focus on an element that is not on screen.
    if (focus_ == FocusTarget::SelectionCheck && !HasSelectionCheck())
        SetFocusTarget(FocusTarget::List);
}

std::vector<int> MainWindow::SelectedItemIndices(bool* allHidden) const
{
    std::vector<int> indices;
    bool all = true;
    if (model_)
    {
        for (int row = 0; row < model_->RowCount(); ++row)
        {
            const ShortcutItem* item = model_->At(row);
            if (!item || selectedKeys_.count(item->key) == 0) continue;
            indices.push_back(model_->rows[row]);
            if (!(item->managed && item->desiredHidden)) all = false;
        }
    }
    if (allHidden) *allHidden = all && !indices.empty();
    return indices;
}

void MainWindow::FocusAfterHiddenMove(const std::wstring& movedKey, int oldGroup, const std::wstring& successorKey)
{
    if (!model_ || model_->filter != FilterMode::Hidden) return;
    const int movedRow = RowForKey(movedKey);
    if (movedRow < 0) return;
    if (model_->GroupOfRow(movedRow) == oldGroup) return;  // it did not move

    // The item flew to another group; the focus stays where the row was, on the
    // shortcut that took its place. The selection follows it (otherwise the next
    // Space would act on the row that flew away).
    int target = RowForKey(successorKey);
    if (target < 0) target = movedRow;  // only one row in the list: stay on it
    focusRow_ = target;
    SelectOnlyRow(target);
    EnsureVisible(focusRow_);
    Invalidate();
    AnnounceFocus();  // the screen reader hears the neighbour, with its group prefix
}

void MainWindow::ToggleSelectedState()
{
    if (!model_) return;
    bool allHidden = true;
    const std::vector<int> itemIndices = SelectedItemIndices(&allHidden);

    // In the 已隐藏 filter a toggle moves the row to another group. Remember where
    // it was and which shortcut was right below it (above when it was the last
    // row) before anything changes: the row index will mean something else after.
    std::wstring movedKey;
    std::wstring successorKey;
    int oldGroup = -1;
    if (model_->filter == FilterMode::Hidden && focusRow_ >= 0 && focusRow_ < model_->RowCount())
    {
        movedKey = RowKey(focusRow_);
        oldGroup = model_->GroupOfRow(focusRow_);
        // The neighbour that will still be there afterwards: every selected row
        // moves to another group in this filter, so take the closest row that is
        // not part of the selection (the previously used next row may itself have
        // been selected and moved to the hidden group).
        for (int r = focusRow_ + 1; r < model_->RowCount() && successorKey.empty(); ++r)
            if (!IsSelectedRow(r)) successorKey = RowKey(r);
        for (int r = focusRow_ - 1; r >= 0 && successorKey.empty(); --r)
            if (!IsSelectedRow(r)) successorKey = RowKey(r);
    }

    if (itemIndices.empty())
    {
        // Nothing is selected: the focused row is the one being acted on.
        if (focusRow_ >= 0) ToggleRow(focusRow_);
    }
    else
    {
        const bool hide = !allHidden;  // all hidden -> restore; mixed -> hide
        if (itemIndices.size() == 1)
        {
            if (callbacks.toggleItem) callbacks.toggleItem(itemIndices[0], hide);
        }
        else if (callbacks.toggleItems)
        {
            callbacks.toggleItems(itemIndices, hide);
        }
    }
    if (!movedKey.empty()) FocusAfterHiddenMove(movedKey, oldGroup, successorKey);
}

void MainWindow::ToggleSelectionCheck()
{
    // The tri-state box left of "N selected": checked -> uncheck them all;
    // unchecked -> check them all; mixed -> check them all (the Windows tri-state
    // checkbox goes indeterminate -> checked, not off).
    bool allHidden = true;
    const std::vector<int> itemIndices = SelectedItemIndices(&allHidden);
    if (itemIndices.size() < 2 || !callbacks.toggleItems) return;
    callbacks.toggleItems(itemIndices, !allHidden);
}

void MainWindow::OnLeftDown(int x, int y, WPARAM keys)
{
    float fx = static_cast<float>(x) / scale_;
    float fy = static_cast<float>(y) / scale_;
    const bool shift = (keys & MK_SHIFT) != 0;
    const bool ctrl = (keys & MK_CONTROL) != 0;
    Layout layout = ComputeLayout();
    focusRingVisible_ = false;

    if (aboutOpen_)
    {
        if (ContainsPoint(layout.dialogOk, fx, fy))
        {
            aboutOpen_ = false;
            Invalidate();
            RefreshCursor();
            return;
        }
        if (ContainsPoint(AboutLinkRect(layout), fx, fy))
        {
            ShellExecuteW(nullptr, L"open", kAuthorUrl, nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        if (!ContainsPoint(layout.dialogCard, fx, fy))
        {
            aboutOpen_ = false;
            Invalidate();
            RefreshCursor();
        }
        return;
    }

    if (filterMenuOpen_)
    {
        // The flyout is modal: a click either picks a radio or dismisses it.
        const FilterMenuGeometry menu = ComputeFilterMenu();
        for (int i = 0; i < kFilterOptionCount; ++i)
        {
            if (!ContainsPoint(menu.items[i], fx, fy)) continue;
            filterMenuFocus_ = i;
            ApplyFilter(kFilterModes[i]);
            return;
        }
        CloseFilterMenu();
        return;
    }

    if (toastVisible_ && toastUndoable_ && ContainsPoint(layout.toastUndo, fx, fy))
    {
        toastVisible_ = false;
        toastHot_ = 0;
        if (callbacks.undo) callbacks.undo();
        Invalidate();
        return;
    }

    if (toastVisible_ && ContainsPoint(layout.toastClose, fx, fy))
    {
        // The InfoBar's close button: dismiss without doing anything else.
        toastVisible_ = false;
        toastHot_ = 0;
        Invalidate();
        return;
    }

    if (toastVisible_ && ContainsPoint(layout.toast, fx, fy))
    {
        // The toast covers the list; clicking it must not toggle a row behind.
        return;
    }

    if (ContainsPoint(layout.search, fx, fy))
    {
        SetFocusTarget(FocusTarget::Search);
        if (!query_.empty() && fx > layout.search.right - kSearchClearHitWidth)
        {
            query_.clear();
            caret_ = anchor_ = 0;
            UpdateQuery();
            return;
        }
        caret_ = CaretFromX(fx, layout);
        anchor_ = caret_;
        selecting_ = true;
        SetCapture(hwnd_);
        Invalidate();
        return;
    }
    if (ContainsPoint(layout.filterButton, fx, fy))
    {
        SetFocusTarget(FocusTarget::Filter);
        OpenFilterMenu();
        return;
    }
    SetFocusTarget(FocusTarget::List);

    if (HasSelectionCheck() &&
        ContainsPoint(Inset(layout.footerCheck, -kCheckHitPad, -kCheckHitPad), fx, fy))
    {
        // The tri-state checkbox beside "N selected": it takes the focus too, so
        // Tab continues from here after a click.
        SetFocusTarget(FocusTarget::SelectionCheck);
        ToggleSelectionCheck();
        return;
    }

    if (ContainsPoint(layout.rescan, fx, fy))
    {
        SetFocusTarget(FocusTarget::Rescan);
        if (callbacks.rescan) callbacks.rescan();
        return;
    }
    if (ContainsPoint(layout.restoreAll, fx, fy))
    {
        SetFocusTarget(FocusTarget::RestoreAll);
        if (callbacks.restoreAll) callbacks.restoreAll();
        return;
    }
    if (ContainsPoint(layout.aboutButton, fx, fy))
    {
        SetFocusTarget(FocusTarget::About);
        aboutOpen_ = true;
        aboutFocusLink_ = false;
        aboutTabbed_ = false;
        Invalidate();
        RefreshCursor();
        return;
    }
    if (ContainsPoint(layout.language, fx, fy))
    {
        SetFocusTarget(FocusTarget::Language);
        ShowLanguageMenu();
        return;
    }
    if (ContainsPoint(layout.autostartCombo, fx, fy) || ContainsPoint(layout.autostartLabel, fx, fy))
    {
        SetFocusTarget(FocusTarget::Autostart);
        ShowAutostartMenu();
        return;
    }

    D2D1_RECT_F headerRect{};
    int headerGroup = HeaderGroupAtPoint(fy, &headerRect);
    if (GroupHasAction(headerGroup))
    {
        D2D1_RECT_F action = GroupActionRect(headerRect, headerGroup);
        if (ContainsPoint(action, fx, fy))
        {
            SetFocusTarget(FocusTarget::HideUninstall);
            if (callbacks.hideUninstallGroup) callbacks.hideUninstallGroup(!GroupAllHidden(headerGroup));
            return;
        }
    }

    // The scrollbar sits on top of the rows: test it before the row hit test,
    // otherwise a press on the thumb toggles whatever row happens to be under it.
    if (contentHeightCache_ > (layout.list.bottom - layout.list.top) + 1.0f &&
        ContainsPoint(layout.scrollbar, fx, fy))
    {
        draggingThumb_ = true;
        dragStartY_ = fy;
        dragStartScroll_ = scroll_;
        SetCapture(hwnd_);
        return;
    }

    if (headerGroup >= 0)
    {
        // A header is not a row: nothing behind it is focused or toggled, and the
        // selection is dropped like a click on empty space.
        focusRow_ = -1;
        ClearSelectionState();
        Invalidate();
        return;
    }

    int row = RowAtPoint(fy, nullptr);
    if (row >= 0)
    {
        // Take the row first, then the focus. SetFocusTarget's "no row yet" branch
        // scrolls to row 0, and running it while focusRow_ is still -1 moved the
        // list out from under the click being handled: the row under the pointer
        // changed before the press finished.
        focusRow_ = row;
        SetFocusTarget(FocusTarget::List);
        if (PointOnCheckbox(row, fx, fy))
        {
            // The checkbox throws the switch for this one row; it also makes the
            // row the selection, as a plain click would.
            SelectOnlyRow(row);
            ToggleRow(row);
        }
        else if (shift)
        {
            if (ctrl) AddSelectionRangeTo(row);  // Ctrl+Shift+click adds the range
            else ExtendSelectionTo(row);
        }
        else if (ctrl)
        {
            ToggleSelectionOfRow(row);
        }
        else
        {
            SelectOnlyRow(row);
        }
        Invalidate();
        return;
    }

    focusRow_ = -1;
    ClearSelectionState();
    Invalidate();
}

void MainWindow::OnLeftUp(int x, int y)
{
    if (draggingThumb_) ReleaseCapture();
    draggingThumb_ = false;
    if (selecting_)
    {
        selecting_ = false;
        ReleaseCapture();
    }
    (void)x;
    (void)y;
    RefreshCursor();
}

void MainWindow::OnMouseWheel(int delta)
{
    if (aboutOpen_ || filterMenuOpen_) return;
    ScrollTo(scroll_ - delta / 120.0f * kRowHeight * 2.4f);
}

void MainWindow::ScrollTo(float offset)
{
    Layout layout = ComputeLayout();
    float viewHeight = layout.list.bottom - layout.list.top;
    float maxScroll = std::max(0.0f, contentHeightCache_ - viewHeight);
    scroll_ = ClampF(offset, 0.0f, maxScroll);
    DemoteHiddenFocus();
    Invalidate();
}

void MainWindow::EnsureVisible(int rowIndex)
{
    Layout layout = ComputeLayout();
    float viewHeight = layout.list.bottom - layout.list.top;

    // How much of the top a pinned group header covers at a given scroll offset.
    // It has to be asked about the destination, not the current position: moving
    // up across a group boundary makes a different header become the pinned one.
    const auto pinnedHeight = [this, &layout](float scroll) { return PinnedHeaderHeightAt(entries_, layout.list.top, scroll); };

    for (const Entry& entry : entries_)
    {
        if (entry.header || entry.value != rowIndex) continue;
        float candidate = scroll_;
        if (entry.top + entry.height > candidate + viewHeight) candidate = entry.top + entry.height - viewHeight;
        for (int pass = 0; pass < 2; ++pass)
        {
            const float covered = pinnedHeight(candidate);
            if (entry.top < candidate + covered) candidate = entry.top - covered;
        }
        scroll_ = candidate;
        break;
    }
    ClampScroll();
    DemoteHiddenFocus();
}

void MainWindow::OnKeyDown(WPARAM key)
{
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    focusRingVisible_ = true;

    if (filterMenuOpen_)
    {
        // Modal like the About card: every key stays inside the flyout.
        auto moveFocus = [this](int delta) {
            filterMenuFocus_ = (filterMenuFocus_ + delta + kFilterOptionCount) % kFilterOptionCount;
            Invalidate();
            PublishAccessibility(ComputeLayout());
            a11y::NotifyFocus(FilterRadioElement(filterMenuFocus_));
        };
        if (key == VK_ESCAPE) CloseFilterMenu();
        else if (key == VK_TAB) moveFocus(shift ? -1 : 1);
        else if (key == VK_DOWN || key == VK_RIGHT) moveFocus(1);
        else if (key == VK_UP || key == VK_LEFT) moveFocus(-1);
        else if (key == VK_RETURN || key == VK_SPACE) ApplyFilter(kFilterModes[filterMenuFocus_]);
        return;
    }

    if (aboutOpen_)
    {
        if (key == VK_ESCAPE)
        {
            aboutOpen_ = false;
            Invalidate();
            RefreshCursor();
        }
        else if (key == VK_TAB)
        {
            aboutFocusLink_ = !aboutFocusLink_;
            aboutTabbed_ = true;
            Invalidate();
            PublishAccessibility(ComputeLayout());
            a11y::NotifyFocus(aboutFocusLink_ ? a11y::Element::DialogLink : a11y::Element::DialogOk);
            return;
        }
        else if (key == VK_RETURN || key == VK_SPACE)
        {
            if (aboutFocusLink_)
            {
                ShellExecuteW(nullptr, L"open", kAuthorUrl, nullptr, nullptr, SW_SHOWNORMAL);
            }
            else
            {
                aboutOpen_ = false;
                Invalidate();
                RefreshCursor();
            }
        }
        return;
    }

    if (ctrl && key == 'F')
    {
        SetFocusTarget(FocusTarget::Search);
        return;
    }

    if (key == VK_TAB)
    {
        CycleFocus(shift);
        return;
    }

    // The menu key and Shift+F10 open the context menu for whatever has focus.
    if (key == VK_APPS || (key == VK_F10 && shift))
    {
        ShowContextForFocus();
        return;
    }
    switch (focus_)
    {
    case FocusTarget::Search:
        HandleSearchKey(key, ctrl, shift);
        return;
    case FocusTarget::Filter:
        if (key == VK_RETURN || key == VK_SPACE || key == VK_DOWN) OpenFilterMenu();
        return;
    case FocusTarget::List:
        HandleListKey(key, shift, ctrl);
        return;
    case FocusTarget::SelectionCheck:
        if (key == VK_RETURN || key == VK_SPACE)
            ToggleSelectionCheck();
        else if (key == VK_ESCAPE)
            SetFocusTarget(FocusTarget::List);
        return;
    case FocusTarget::Rescan:
        if ((key == VK_RETURN || key == VK_SPACE) && callbacks.rescan) callbacks.rescan();
        return;
    case FocusTarget::RestoreAll:
        if ((key == VK_RETURN || key == VK_SPACE) && callbacks.restoreAll) callbacks.restoreAll();
        return;
    case FocusTarget::HideUninstall:
        if ((key == VK_RETURN || key == VK_SPACE) && callbacks.hideUninstallGroup)
            callbacks.hideUninstallGroup(!GroupAllHidden(0));
        return;
    case FocusTarget::Autostart:
        if (key == VK_RETURN || key == VK_SPACE)
            ShowAutostartMenu();
        else if (key == VK_UP || key == VK_LEFT)
            CycleAutostart(-1);
        else if (key == VK_DOWN || key == VK_RIGHT)
            CycleAutostart(1);
        return;
    case FocusTarget::Language:
        if (key == VK_RETURN || key == VK_SPACE)
            ShowLanguageMenu();
        else if (key == VK_UP || key == VK_LEFT)
            CycleLanguage(-1);
        else if (key == VK_DOWN || key == VK_RIGHT)
            CycleLanguage(1);
        return;
    case FocusTarget::About:
        if (key == VK_RETURN || key == VK_SPACE)
        {
            aboutOpen_ = true;
            aboutFocusLink_ = false;
            aboutTabbed_ = false;
            Invalidate();
            RefreshCursor();
        }
        return;
    }
}

void MainWindow::HandleSearchKey(WPARAM key, bool ctrl, bool shift)
{
    auto moveCaret = [this, shift](long delta) {
        long next = static_cast<long>(caret_) + delta;
        long limit = static_cast<long>(query_.size());
        next = next < 0 ? 0 : (next > limit ? limit : next);
        caret_ = static_cast<size_t>(next);
        if (!shift) anchor_ = caret_;
        caretVisible_ = true;
        Invalidate();
    };

    switch (key)
    {
    case VK_ESCAPE:
        if (HasSelection())
        {
            anchor_ = caret_;
            Invalidate();
        }
        else if (!query_.empty())
        {
            query_.clear();
            caret_ = anchor_ = 0;
            UpdateQuery();
        }
        else
        {
            SetFocusTarget(FocusTarget::List);
        }
        return;
    case VK_LEFT:
        moveCaret(-1);
        return;
    case VK_RIGHT:
        moveCaret(1);
        return;
    case VK_HOME:
        caret_ = 0;
        if (!shift) anchor_ = caret_;
        caretVisible_ = true;
        Invalidate();
        return;
    case VK_END:
        caret_ = query_.size();
        if (!shift) anchor_ = caret_;
        caretVisible_ = true;
        Invalidate();
        return;
    case VK_DOWN:
        // Down from the field moves into the result list, like a combo box; that
        // is keyboard entry, so the list may adopt and reveal its first row.
        SetFocusTarget(FocusTarget::List, true);
        return;
    case VK_BACK:
        if (HasSelection())
            DeleteSelection();
        else if (caret_ > 0)
        {
            query_.erase(caret_ - 1, 1);
            --caret_;
            anchor_ = caret_;
            UpdateQuery();
        }
        return;
    case VK_DELETE:
        if (HasSelection())
            DeleteSelection();
        else if (caret_ < query_.size())
        {
            query_.erase(caret_, 1);
            anchor_ = caret_;
            UpdateQuery();
        }
        return;
    case 'A':
        if (ctrl)
        {
            anchor_ = 0;
            caret_ = query_.size();
            Invalidate();
        }
        return;
    case 'C':
        if (ctrl) CopySelection(false);
        return;
    case 'X':
        if (ctrl) CopySelection(true);
        return;
    case 'V':
        if (ctrl) PasteFromClipboard();
        return;
    default:
        return;
    }
}

void MainWindow::HandleListKey(WPARAM key, bool shift, bool ctrl)
{
    const int rows = model_ ? model_->RowCount() : 0;
    if (rows <= 0) return;

    // Applies the focus change the movement keys just made: Shift extends the
    // range from the anchor, a plain move collapses to one row, Ctrl only moved
    // the focus and leaves the selection alone.
    const auto applyFocusMove = [this, shift, ctrl](int previousRow) {
        if (shift)
        {
            int anchorRow = RowForKey(anchorKey_);
            if (anchorRow < 0)
            {
                // No anchor (first Shift after Esc, or after Tab into the list):
                // the range starts at the row focus was on before this move.
                anchorRow = previousRow >= 0 ? previousRow : focusRow_;
                anchorKey_ = RowKey(anchorRow);
            }
            selectedKeys_.clear();
            for (int r = std::min(anchorRow, focusRow_); r <= std::max(anchorRow, focusRow_); ++r)
                selectedKeys_.insert(RowKey(r));
        }
        else if (!ctrl)
        {
            SelectOnlyRow(focusRow_);
        }
        Invalidate();
        AnnounceFocus();
    };

    if (key == VK_ESCAPE)
    {
        // Leave the multi-selection entirely: nothing selected, no focused row.
        ClearSelectionState();
        focusRow_ = -1;
        Invalidate();
        return;
    }
    if (ctrl && key == 'A')
    {
        SelectAllRows();
        Invalidate();
        return;
    }
    if (ctrl && key == VK_SPACE)
    {
        // Toggle one row's membership of the selection (the keyboard Ctrl+click).
        if (focusRow_ >= 0)
        {
            ToggleSelectionOfRow(focusRow_);
            Invalidate();
            AnnounceFocus();
        }
        return;
    }

    const int previousRow = focusRow_;
    switch (key)
    {
    case VK_DOWN:
        focusRow_ = std::min(focusRow_ + 1, rows - 1);
        if (focusRow_ < 0) focusRow_ = 0;
        EnsureVisible(focusRow_);
        applyFocusMove(previousRow);
        return;
    case VK_UP:
        if (focusRow_ <= 0)
        {
            if (!shift) SetFocusTarget(FocusTarget::Search);
            return;
        }
        focusRow_ = focusRow_ - 1;
        EnsureVisible(focusRow_);
        applyFocusMove(previousRow);
        return;
    case VK_HOME:
        focusRow_ = 0;
        EnsureVisible(focusRow_);
        applyFocusMove(previousRow);
        return;
    case VK_END:
        focusRow_ = rows - 1;
        EnsureVisible(focusRow_);
        applyFocusMove(previousRow);
        return;
    case VK_NEXT:
    case VK_PRIOR:
    {
        // Page = move the content by one screenful and take the focus with it:
        // the focused row keeps its place on screen, so the view really moves.
        const Layout layout = ComputeLayout();
        // Only the area below a pinned header is usable, and only rows that are
        // fully on screen count: counting a partially visible row made the next
        // page skip a row that was then never shown.
        const float topBound = layout.list.top + PinnedHeaderHeightAt(entries_, layout.list.top, scroll_);
        int visible = 0;
        for (const Entry& entry : entries_)
        {
            if (entry.header) continue;
            const float top = layout.list.top + entry.top - scroll_;
            if (top >= topBound && top + entry.height <= layout.list.bottom) ++visible;
        }
        if (visible < 1) visible = 1;

        float anchorOffset = 0.0f;  // where the focused row sits now, in content pixels
        if (focusRow_ >= 0)
        {
            for (const Entry& entry : entries_)
            {
                if (entry.header || entry.value != focusRow_) continue;
                anchorOffset = entry.top - scroll_;
                break;
            }
        }

        const int start = focusRow_ >= 0 ? focusRow_ : 0;
        int target = key == VK_NEXT ? start + visible : start - visible;
        if (target < 0) target = 0;
        if (target > rows - 1) target = rows - 1;

        for (const Entry& entry : entries_)
        {
            if (entry.header || entry.value != target) continue;
            scroll_ = entry.top - anchorOffset;
            break;
        }
        focusRow_ = target;
        ClampScroll();
        EnsureVisible(focusRow_);  // edges and the pinned header still win
        applyFocusMove(previousRow);
        return;
    }
    case VK_SPACE:
    case VK_RETURN:
        // Enter throws the same switch as Space and the checkbox. Opening the
        // location moved to the context menu when double click let go of it.
        ToggleSelectedState();
        return;
    default:
        return;
    }
}

void MainWindow::SetFocusTarget(FocusTarget target, bool adoptFirstRow)
{
    focus_ = target;
    searchFocused_ = (target == FocusTarget::Search);

    if (searchFocused_)
    {
        SetTimer(hwnd_, 1, 530, nullptr);
        ImmAssociateContextEx(hwnd_, nullptr, IACE_DEFAULT);
        UpdateImePosition();
    }
    else
    {
        KillTimer(hwnd_, 1);
        composition_.clear();
    }

    if (target != FocusTarget::Search) KillTimer(hwnd_, 3);
    if (target != FocusTarget::List) lastAnnouncedGroup_ = -1;
    if (adoptFirstRow && target == FocusTarget::List && model_ && model_->RowCount() > 0 && focusRow_ < 0)
    {
        focusRow_ = 0;
        SelectOnlyRow(focusRow_);  // tabbing in selects the row, as it always did
        EnsureVisible(focusRow_);
    }
    Invalidate();
    AnnounceFocus();
}

void MainWindow::CycleFocus(bool backwards)
{
    static const FocusTarget order[] = {FocusTarget::Search,  FocusTarget::Filter, FocusTarget::List,
                                        FocusTarget::SelectionCheck, FocusTarget::Rescan,
                                        FocusTarget::RestoreAll, FocusTarget::HideUninstall,
                                        FocusTarget::Autostart, FocusTarget::Language,
                                        FocusTarget::About};
    const int count = static_cast<int>(sizeof(order) / sizeof(order[0]));
    int index = 0;
    for (int i = 0; i < count; ++i)
        if (order[i] == focus_) index = i;

    // Step over controls that are currently off-screen.
    for (int step = 0; step < count; ++step)
    {
        index = (index + (backwards ? count - 1 : 1)) % count;
        if (IsFocusTargetAvailable(order[index]))
        {
            // Keyboard entry into the list: give it a row and bring that row into
            // view, which is what Tab is expected to do.
            SetFocusTarget(order[index], order[index] == FocusTarget::List);
            return;
        }
    }
}

void MainWindow::CycleAutostart(int delta)
{
    const AutostartMode modes[] = {AutostartMode::Off, AutostartMode::Once, AutostartMode::Watch, AutostartMode::Silent};
    const int count = static_cast<int>(sizeof(modes) / sizeof(modes[0]));
    int index = 0;
    for (int i = 0; i < count; ++i)
        if (modes[i] == autostart_) index = i;
    index = (index + delta + count) % count;
    SetAutostartMode(modes[index]);
    if (callbacks.autostartChanged) callbacks.autostartChanged(modes[index]);
}

void MainWindow::CycleLanguage(int delta)
{
    const auto& languages = i18n::Available();
    if (languages.empty()) return;

    int index = 0;
    for (int i = 0; i < static_cast<int>(languages.size()); ++i)
        if (EqualsI(languages[i].code, i18n::CurrentCode())) index = i;
    index = (index + delta + static_cast<int>(languages.size())) % static_cast<int>(languages.size());
    ApplyLanguage(languages[index].code);
}

void MainWindow::SetLanguageQuiet(const std::wstring& code)
{
    if (!i18n::SetLanguage(code)) return;
    RefreshText();
    if (model_)
    {
        model_->Recompute();
        RebuildDisplay();
    }
    Invalidate();
}

void MainWindow::ApplyLanguage(const std::wstring& code)
{
    if (!i18n::SetLanguage(code)) return;
    RefreshText();
    if (model_)
    {
        model_->Recompute();
        RebuildDisplay();
    }
    Invalidate();
    if (callbacks.languageChanged) callbacks.languageChanged(code);
}

bool MainWindow::HideActionRect(D2D1_RECT_F& rect)
{
    if (!model_ || entries_.empty()) return false;
    if (!GroupHasAction(0)) return false;
    if (!entries_[0].header || entries_[0].value != 0) return false;

    Layout layout = ComputeLayout();

    // Where the group-0 header is drawn: pinned at the top when it is the sticky
    // one, at its natural position when nothing is pinned, and not at all once
    // another group's header has taken over.
    const PinnedHeader pin = PinnedHeaderAt(entries_, layout.list.top, scroll_);
    float top = 0.0f;
    if (pin.index == 0)
    {
        top = pin.top;
    }
    else if (pin.index < 0)
    {
        top = layout.list.top + entries_[0].top - scroll_;
    }
    else
    {
        return false;
    }

    D2D1_RECT_F header = Rect(layout.list.left, top, layout.list.right, top + kHeaderHeight);
    D2D1_RECT_F action = GroupActionRect(header, 0);

    // Only treat it as focusable when the whole button sits inside the viewport.
    if (action.top < layout.list.top || action.bottom > layout.list.bottom) return false;

    rect = action;
    return true;
}

bool MainWindow::IsFocusTargetAvailable(FocusTarget target)
{
    if (target == FocusTarget::SelectionCheck) return HasSelectionCheck();
    if (target != FocusTarget::HideUninstall) return true;
    D2D1_RECT_F rect{};
    return HideActionRect(rect);
}

void MainWindow::DemoteHiddenFocus()
{
    if (focus_ == FocusTarget::HideUninstall && !IsFocusTargetAvailable(focus_))
        SetFocusTarget(FocusTarget::List);
}

void MainWindow::DrawFocusRing()
{
    // The accent (blue) ring marks the focused row. After a mouse click
    // focusRingVisible_ is false and the ring must not mark a row that merely
    // has the focus: in a multi-selection it is drawn only when the focused row
    // is itself selected (Ctrl+click can take the focused row out of the set,
    // leaving a focused-but-unselected row that has no business looking selected).
    // With the keyboard (focusRingVisible_ true) the ring is the focus indication
    // and is shown whether or not the focused row is selected, as it always was.
    const bool focusedInMultiSet = focus_ == FocusTarget::List && selectedKeys_.size() > 1 &&
                                   focusRow_ >= 0 && IsSelectedRow(focusRow_);
    if (aboutOpen_ || filterMenuOpen_ ||
        (!focusRingVisible_ && !focusedInMultiSet && focus_ != FocusTarget::SelectionCheck))
        return;

    Layout layout = ComputeLayout();
    D2D1_RECT_F rect{0.0f, 0.0f, 0.0f, 0.0f};
    float radius = 4.0f;

    switch (focus_)
    {
    case FocusTarget::Search:
        rect = layout.search;
        radius = kRadius;
        break;
    case FocusTarget::Rescan:
        rect = layout.rescan;
        break;
    case FocusTarget::RestoreAll:
        rect = layout.restoreAll;
        break;
    case FocusTarget::Autostart:
        rect = layout.autostartCombo;
        break;
    case FocusTarget::Language:
        rect = layout.language;
        radius = kRadius;
        break;
    case FocusTarget::About:
        rect = layout.aboutButton;
        break;
    case FocusTarget::Filter:
        rect = layout.filterButton;
        break;
    case FocusTarget::SelectionCheck:
        rect = Inset(layout.footerCheck, -3.0f, -3.0f);
        radius = 6.0f;
        break;
    case FocusTarget::HideUninstall:
        if (!HideActionRect(rect)) return;
        break;
    case FocusTarget::List:
        if (entries_.empty())
        {
            // Nothing to point at, so the list area itself shows the focus.
            rect = Rect(layout.list.left + 8.0f, layout.list.top + 6.0f, layout.list.right - 8.0f,
                        layout.list.bottom - 8.0f);
            break;
        }
        for (const Entry& entry : entries_)
        {
            if (entry.header || entry.value != focusRow_) continue;
            float top = layout.list.top + entry.top - scroll_;
            if (top + entry.height < layout.list.top || top > layout.list.bottom) break;
            rect = Rect(layout.list.left + 8.0f, top + 2.0f, layout.list.right - 8.0f,
                        top + entry.height - 2.0f);
            break;
        }
        break;
    }

    if (rect.right > rect.left) painter_.StrokeRound(rect, radius, theme_.accent, 2.0f);
}

void MainWindow::DrawSelectionMarks()
{
    // More than one row selected: the fill alone is easy to miss. Every selected
    // row that is not the focused one gets a grey outline; the focused row keeps
    // the accent (blue) ring that DrawFocusRing draws (it is shown in a
    // multi-selection even after a mouse click hides the keyboard focus ring).
    if (aboutOpen_ || !model_ || selectedKeys_.size() < 2) return;

    const Layout layout = ComputeLayout();
    const float covered = PinnedHeaderHeightAt(entries_, layout.list.top, scroll_);
    painter_.PushClip(Rect(layout.list.left, layout.list.top + covered, layout.list.right, layout.list.bottom));
    for (const Entry& entry : entries_)
    {
        if (entry.header || !IsSelectedRow(entry.value)) continue;
        if (entry.value == focusRow_) continue;  // that one has the accent ring
        const float top = layout.list.top + entry.top - scroll_;
        if (top + entry.height < layout.list.top || top > layout.list.bottom) continue;
        painter_.StrokeRound(Rect(layout.list.left + 8.0f, top + 2.0f, layout.list.right - 8.0f,
                                  top + entry.height - 2.0f),
                             4.0f, theme_.textDim, 2.0f);
    }
    painter_.PopClip();
}
void MainWindow::OnChar(wchar_t ch)
{
    if (!searchFocused_) return;
    if (ch < 32) return;
    InsertText(std::wstring(1, ch));
}

void MainWindow::OnImeStartComposition()
{
    UpdateImePosition();
}

void MainWindow::OnImeComposition(LPARAM flags)
{
    if (!searchFocused_) return;
    HIMC context = ImmGetContext(hwnd_);
    if (!context) return;

    if (flags & GCS_RESULTSTR)
    {
        LONG bytes = ImmGetCompositionStringW(context, GCS_RESULTSTR, nullptr, 0);
        if (bytes > 0)
        {
            std::wstring result(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
            ImmGetCompositionStringW(context, GCS_RESULTSTR, result.data(), bytes);
            composition_.clear();
            InsertText(result);
        }
        else
        {
            composition_.clear();
            UpdateQuery();
        }
    }
    if (flags & GCS_COMPSTR)
    {
        LONG bytes = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0);
        if (bytes > 0)
        {
            composition_.assign(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
            ImmGetCompositionStringW(context, GCS_COMPSTR, composition_.data(), bytes);
        }
        else
        {
            composition_.clear();
        }
        UpdateImePosition();
        Invalidate();
    }
    ImmReleaseContext(hwnd_, context);
}

void MainWindow::OnImeEndComposition()
{
    composition_.clear();
    Invalidate();
}

void MainWindow::UpdateImePosition()
{
    if (!hwnd_) return;
    HIMC context = ImmGetContext(hwnd_);
    if (!context) return;

    Layout layout = ComputeLayout();
    IDWriteTextFormat* format = painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
    float offset = painter_.TextWidth(query_ + composition_, format);
    LONG x = static_cast<LONG>((layout.search.left + 36.0f + offset) * scale_);
    LONG y = static_cast<LONG>((layout.search.top + 18.0f) * scale_);

    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos.x = x;
    composition.ptCurrentPos.y = y;
    ImmSetCompositionWindow(context, &composition);

    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    candidate.dwStyle = CFS_CANDIDATEPOS;
    candidate.ptCurrentPos.x = x;
    candidate.ptCurrentPos.y = y;
    ImmSetCandidateWindow(context, &candidate);

    LOGFONTW font{};
    font.lfHeight = static_cast<LONG>(-16 * scale_);
    wcscpy_s(font.lfFaceName, L"Microsoft YaHei UI");
    ImmSetCompositionFontW(context, &font);

    ImmReleaseContext(hwnd_, context);
}

void MainWindow::ShowLanguageMenu()
{
    Layout layout = ComputeLayout();
    POINT point{static_cast<LONG>(layout.language.left * scale_),
                static_cast<LONG>(layout.language.bottom * scale_)};
    ClientToScreen(hwnd_, &point);

    HMENU menu = CreatePopupMenu();
    const auto& languages = i18n::Available();
    // Follow the system locale, resolved from the mapping table on every start.
    AppendMenuW(menu, MF_STRING | (i18n::IsFollowingSystem() ? MF_CHECKED : 0), 1000, i18n::T(L"lang.system"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    for (int i = 0; i < static_cast<int>(languages.size()); ++i)
    {
        UINT flags = MF_STRING;
        if (!i18n::IsFollowingSystem() && EqualsI(languages[i].code, i18n::CurrentCode())) flags |= MF_CHECKED;
        AppendMenuW(menu, flags, 1001 + i, languages[i].nativeName.c_str());
    }

    SetForegroundWindow(hwnd_);
    int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (command == 1000)
    {
        ApplyLanguage(std::wstring());  // empty means "follow the system"
    }
    else if (command >= 1001 && command < 1001 + static_cast<int>(languages.size()))
    {
        ApplyLanguage(languages[command - 1001].code);
    }
    PostMessage(hwnd_, WM_NULL, 0, 0);
}

void MainWindow::ShowAutostartMenu()
{
    Layout layout = ComputeLayout();
    POINT point{static_cast<LONG>(layout.autostartCombo.left * scale_),
                static_cast<LONG>(layout.autostartCombo.bottom * scale_)};
    ClientToScreen(hwnd_, &point);

    HMENU menu = CreatePopupMenu();
    const AutostartMode modes[] = {AutostartMode::Off, AutostartMode::Once, AutostartMode::Watch, AutostartMode::Silent};
    const wchar_t* labels[] = {i18n::T(L"autostart.off"), i18n::T(L"autostart.once"), i18n::T(L"autostart.watch"), i18n::T(L"autostart.silent")};
    const int count = static_cast<int>(sizeof(modes) / sizeof(modes[0]));
    for (int i = 0; i < count; ++i)
    {
        UINT flags = MF_STRING;
        if (autostart_ == modes[i]) flags |= MF_CHECKED;
        AppendMenuW(menu, flags, 1100 + i, labels[i]);
    }


    if (IsPortableMode())
    {
        // The task lives in Windows, not in the portable folder: say so.
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, i18n::T(L"autostart.portable_note"));
    }
    SetForegroundWindow(hwnd_);
    int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (command >= 1100 && command < 1100 + count)
    {
        autostart_ = modes[command - 1100];
        RefreshText();
        if (callbacks.autostartChanged) callbacks.autostartChanged(autostart_);
    }
    PostMessage(hwnd_, WM_NULL, 0, 0);
}

void MainWindow::ShowToast(const std::wstring& text, bool undoable, ToastSeverity severity)
{
    toastText_ = text;
    toastUndoable_ = undoable;
    toastSeverity_ = severity;
    toastVisible_ = true;
    toastHot_ = 0;
    SetTimer(hwnd_, 2, 6000, nullptr);
    Invalidate();
}

bool MainWindow::InitOffscreen()
{
    if (!painter_.Init()) return false;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic_.GetAddressOf()));
    return true;
}

void MainWindow::RenderTo(ID2D1RenderTarget* target, float width, float height, bool dark)
{
    theme_ = MakeTheme(dark);
    clientWidth_ = static_cast<int>(width);
    clientHeight_ = static_cast<int>(height);
    scale_ = 1.0f;
    painter_.SetTarget(target);
    painter_.SetScale(1.0f);
    if (model_) model_->Recompute();
    RebuildDisplay();
    if (previewScroll_ >= 0.0f)
    {
        scroll_ = previewScroll_;
        ClampScroll();
    }
    RefreshText();
    Draw();
}

void MainWindow::SetAboutOpen(bool open)
{
    aboutOpen_ = open;
    Invalidate();
    RefreshCursor();
}

D2D1_RECT_F MainWindow::AboutLinkRect(const Layout& layout)
{
    const auto& card = layout.dialogCard;
    const float left = card.left + kPad;
    IDWriteTextFormat* format = painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
    float labelWidth = painter_.TextWidth(i18n::T(L"about.author"), format, 200.0f);
    float nameWidth = painter_.TextWidth(i18n::T(L"about.author_name"), format, 300.0f);
    // DWrite drops trailing whitespace from text metrics, so the gap has to be
    // explicit rather than relying on the trailing space in the label.
    float gap = 5.0f;
    return Rect(left + labelWidth + gap, card.top + 118.0f, left + labelWidth + gap + nameWidth + 2.0f,
                card.top + 140.0f);
}

void MainWindow::DrawAbout(const Layout& layout)
{
    float width = static_cast<float>(clientWidth_) / scale_;
    float height = static_cast<float>(clientHeight_) / scale_;
    painter_.FillRect(Rect(0.0f, 0.0f, width, height), theme_.scrim);

    const D2D1_RECT_F card = layout.dialogCard;
    painter_.FillRound(card, 8.0f, theme_.dialogBg);
    painter_.StrokeRound(card, 8.0f, theme_.dialogStroke, 1.0f);

    const float left = card.left + kPad;
    const float right = card.right - kPad;

    painter_.Text(i18n::T(L"about.title"),
                  painter_.Format(20.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, L"Segoe UI Variable Display"),
                  Rect(left, card.top + 18.0f, right, card.top + 50.0f), theme_.text);

    painter_.Text(i18n::T(L"about.free"), painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL),
                  Rect(left, card.top + 60.0f, right, card.top + 82.0f), theme_.text);
    painter_.Text(i18n::T(L"about.license"), painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL),
                  Rect(left, card.top + 84.0f, right, card.top + 106.0f), theme_.textDim);

    D2D1_RECT_F link = AboutLinkRect(layout);
    painter_.Text(i18n::T(L"about.author"), painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL),
                  Rect(left, link.top, link.left, link.bottom), theme_.textDim);
    painter_.Text(i18n::T(L"about.author_name"), painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL), link,
                  theme_.link);
    painter_.Text(kAuthorDisplay, painter_.Format(11.5f, DWRITE_FONT_WEIGHT_NORMAL),
                  Rect(left, card.top + 142.0f, right, card.top + 162.0f), theme_.textFaint);
    if (hotControl_ == 8 || aboutFocusLink_)
        painter_.Line(D2D1::Point2F(link.left, link.bottom - 2.0f),
                      D2D1::Point2F(link.right, link.bottom - 2.0f), theme_.link, 1.0f);

    painter_.FillRound(layout.dialogOk, 4.0f, theme_.accent);
    painter_.Text(i18n::T(L"about.ok"), painter_.Format(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD), layout.dialogOk,
                  theme_.onAccent, DWRITE_TEXT_ALIGNMENT_CENTER);

    if (focusRingVisible_)
    {
        if (aboutFocusLink_)
            painter_.StrokeRound(Rect(link.left - 5.0f, link.top + 1.0f, link.right + 5.0f, link.bottom - 1.0f),
                                 3.0f, theme_.accent, 2.0f);
        else
            painter_.StrokeRound(Rect(layout.dialogOk.left - 3.0f, layout.dialogOk.top - 3.0f,
                                      layout.dialogOk.right + 3.0f, layout.dialogOk.bottom + 3.0f),
                                 6.0f, theme_.text, 1.5f);
    }
}
namespace {

bool WriteClipboardText(HWND hwnd, const std::wstring& text)
{
    if (text.empty()) return false;
    if (!OpenClipboard(hwnd)) return false;

    bool ok = false;
    if (EmptyClipboard())
    {
        size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (memory)
        {
            void* target = GlobalLock(memory);
            if (target)
            {
                memcpy(target, text.c_str(), bytes);
                GlobalUnlock(memory);
                if (SetClipboardData(CF_UNICODETEXT, memory))
                    ok = true;
                else
                    GlobalFree(memory);
            }
            else
            {
                GlobalFree(memory);
            }
        }
    }
    CloseClipboard();
    return ok;
}

std::wstring ReadClipboardText(HWND hwnd)
{
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(hwnd)) return {};

    std::wstring text;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT))
    {
        if (const wchar_t* source = static_cast<const wchar_t*>(GlobalLock(data)))
        {
            text = source;
            GlobalUnlock(data);
        }
    }
    CloseClipboard();

    if (text.size() > kMaxClipboardLength) text.resize(kMaxClipboardLength);

    // A search box is a single line: fold line breaks and tabs into spaces.
    std::wstring cleaned;
    cleaned.reserve(text.size());
    for (wchar_t ch : text)
    {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t')
        {
            if (!cleaned.empty() && cleaned.back() != L' ') cleaned.push_back(L' ');
        }
        else
        {
            cleaned.push_back(ch);
        }
    }
    while (!cleaned.empty() && cleaned.back() == L' ') cleaned.pop_back();
    size_t start = 0;
    while (start < cleaned.size() && cleaned[start] == L' ') ++start;
    return cleaned.substr(start);
}

}  // namespace

std::wstring MainWindow::SelectedText() const
{
    size_t from = std::min(caret_, anchor_);
    size_t to = std::max(caret_, anchor_);
    if (from >= query_.size()) return {};
    if (to > query_.size()) to = query_.size();
    return query_.substr(from, to - from);
}

void MainWindow::ClampCaret()
{
    if (caret_ > query_.size()) caret_ = query_.size();
    if (anchor_ > query_.size()) anchor_ = query_.size();
}

void MainWindow::DeleteSelection()
{
    if (!HasSelection()) return;
    size_t from = std::min(caret_, anchor_);
    size_t to = std::max(caret_, anchor_);
    if (from > query_.size()) from = query_.size();
    if (to > query_.size()) to = query_.size();
    if (to <= from)
    {
        caret_ = anchor_ = from;
        return;
    }
    query_.erase(from, to - from);
    caret_ = anchor_ = from;
    caretVisible_ = true;
    UpdateQuery();
}

void MainWindow::InsertText(const std::wstring& incoming)
{
    if (incoming.empty()) return;

    // Keep the field bounded: every keystroke measures prefixes of this string,
    // so an accidental paste of a whole document would stall the UI.
    size_t from = std::min(caret_, anchor_);
    size_t to = std::max(caret_, anchor_);
    if (from > query_.size()) from = query_.size();
    if (to > query_.size()) to = query_.size();
    if (to < from) to = from;

    size_t room = kMaxQueryLength > (query_.size() - (to - from)) ? kMaxQueryLength - (query_.size() - (to - from)) : 0;
    std::wstring text = incoming.size() > room ? incoming.substr(0, room) : incoming;
    if (text.empty() && to == from) return;

    query_.erase(from, to - from);
    query_.insert(from, text);
    caret_ = anchor_ = from + text.size();
    caretVisible_ = true;
    UpdateQuery();
    UpdateImePosition();
}

void MainWindow::CopySelection(bool cut)
{
    std::wstring text = HasSelection() ? SelectedText() : query_;
    if (text.empty()) return;
    if (!WriteClipboardText(hwnd_, text)) return;
    if (cut && HasSelection()) DeleteSelection();
}

void MainWindow::PasteFromClipboard()
{
    std::wstring text = ReadClipboardText(hwnd_);
    if (!text.empty()) InsertText(text);
}

size_t MainWindow::CaretFromX(float x, const Layout& layout)
{
    // Hit-testing one layout is exact (it accounts for kerning) and constant
    // time; measuring every prefix was O(n) layouts per mouse move.
    IDWriteTextFormat* format = painter_.Format(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
    if (!format || !painter_.DWrite()) return query_.size();

    const float width = std::max(1.0f, layout.searchText.right - layout.searchText.left);
    const float height = std::max(1.0f, layout.searchText.bottom - layout.searchText.top);

    ComPtr<IDWriteTextLayout> textLayout;
    if (FAILED(painter_.DWrite()->CreateTextLayout(query_.c_str(), static_cast<UINT32>(query_.size()), format,
                                                   width, height, textLayout.GetAddressOf())))
        return query_.size();
    textLayout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    BOOL trailing = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS metrics{};
    if (FAILED(textLayout->HitTestPoint(x - layout.searchText.left, height * 0.5f, &trailing, &inside, &metrics)))
        return query_.size();

    size_t index = metrics.textPosition + (trailing ? 1u : 0u);
    return std::min<size_t>(index, query_.size());
}

void MainWindow::OnRightClick(int x, int y)
{
    if (aboutOpen_ || filterMenuOpen_) return;  // the flyout is modal for the mouse too

    float fx = static_cast<float>(x) / scale_;
    float fy = static_cast<float>(y) / scale_;
    Layout layout = ComputeLayout();

    // A pinned header covers the row under it; the menu must not act on that row.
    D2D1_RECT_F band{};
    if (HeaderGroupAtPoint(fy, &band) >= 0) return;

    int row = RowAtPoint(fy, nullptr);
    if (row >= 0)
    {
        ShowContextMenu(row);
        return;
    }
    if (!ContainsPoint(layout.search, fx, fy)) return;

    if (!searchFocused_) SetSearchFocus(true);

    size_t position = CaretFromX(fx, layout);
    if (!HasSelection() || position < std::min(caret_, anchor_) || position > std::max(caret_, anchor_))
    {
        caret_ = position;
        anchor_ = position;
    }
    Invalidate();
    ShowSearchMenu();
}

void MainWindow::ShowContextForFocus()
{
    // Guard against a second request while a menu is already up.
    if (menuOpen_) return;
    menuOpen_ = true;

    switch (focus_)
    {
    case FocusTarget::Search: ShowSearchMenu(); break;
    case FocusTarget::Autostart: ShowAutostartMenu(); break;
    case FocusTarget::Language: ShowLanguageMenu(); break;
    default:
        if (model_ && model_->RowCount() > 0)
        {
            SetFocusTarget(FocusTarget::List);
            ShowContextMenu(focusRow_ >= 0 ? focusRow_ : 0, true);
        }
        break;
    }

    menuOpen_ = false;
}

void MainWindow::ShowSystemMenu(const POINT& screenPoint)
{
    // Show a copy of the window's system menu. TrackPopupMenu on the
    // GetSystemMenu handle itself fails with ERROR_INVALID_MENU_HANDLE (1401)
    // while PowerToys' Always On Top is running (a known PowerToys bug), so
    // clone the items into a popup of our own and show that. GetMenuItemInfoW
    // carries everything the menu shows: the text with its & mnemonic, fType /
    // fState (so restore / move / size follow the window state), the command id
    // and hbmpItem — the stock HBMMENU_POPUP_* icons for restore / minimize /
    // maximize / close. InsertMenuItemW keeps them all; AppendMenuW dropped the
    // icons. The chosen id still goes through WM_SYSCOMMAND, so Windows
    // performs the command as usual.
    HMENU system = GetSystemMenu(hwnd_, FALSE);
    if (!system) return;
    HMENU popup = CreatePopupMenu();
    if (!popup) return;

    const int count = GetMenuItemCount(system);
    for (int i = 0; i < count; ++i)
    {
        MENUITEMINFOW src{};
        src.cbSize = sizeof(src);
        src.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_BITMAP | MIIM_STRING | MIIM_CHECKMARKS;
        wchar_t text[256]{};
        src.dwTypeData = text;
        src.cch = 255;
        if (!GetMenuItemInfoW(system, static_cast<UINT>(i), TRUE, &src)) continue;

        MENUITEMINFOW item{};
        item.cbSize = sizeof(item);
        item.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_BITMAP | MIIM_CHECKMARKS;
        item.fType = src.fType;
        item.fState = src.fState;
        item.wID = src.wID;
        item.hbmpItem = src.hbmpItem;
        item.hbmpChecked = src.hbmpChecked;
        item.hbmpUnchecked = src.hbmpUnchecked;
        if ((src.fType & MFT_SEPARATOR) == 0)
        {
            item.fMask |= MIIM_STRING;
            item.dwTypeData = text;
            item.cch = static_cast<UINT>(wcslen(text));
        }
        InsertMenuItemW(popup, static_cast<UINT>(i), TRUE, &item);
    }

    // Same foreground handshake as the other menus: without it the popup may not
    // dismiss on an outside click when the window was not foreground.
    SetForegroundWindow(hwnd_);
    const int command = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPoint.x, screenPoint.y, 0,
                                       hwnd_, nullptr);
    DestroyMenu(popup);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command) PostMessageW(hwnd_, WM_SYSCOMMAND, static_cast<WPARAM>(command), 0);
}

void MainWindow::ShowContextMenu(int rowIndex, bool fromKeyboard)
{
    if (!model_) return;
    const ShortcutItem* item = model_->At(rowIndex);
    if (!item) return;

    focusRow_ = rowIndex;
    SetFocusTarget(FocusTarget::List);

    // A right click (or the menu key) on a row outside the selection makes that
    // row the only selected one first. On a selected row the selection stays and
    // the menu acts on all of it.
    if (!IsSelectedRow(rowIndex)) SelectOnlyRow(rowIndex);

    std::vector<std::wstring> selection;  // keys, in row order
    int hiddenSelected = 0;
    for (int row = 0; row < model_->RowCount(); ++row)
    {
        const ShortcutItem* candidate = model_->At(row);
        if (!candidate || selectedKeys_.count(candidate->key) == 0) continue;
        selection.push_back(candidate->key);
        if (candidate->managed && candidate->desiredHidden) ++hiddenSelected;
    }
    const int total = static_cast<int>(selection.size());
    const bool multi = total > 1;
    // Several rows selected: offer only what is possible when they all agree (all
    // shown -> Hide only, all hidden -> Show only). When they are mixed, offer
    // "Invert N selected" first and both explicit directions below it.
    const bool allShown = hiddenSelected == 0;
    const bool allHidden = hiddenSelected == total;
    const bool mixed = !allShown && !allHidden;
    const bool willHide = !(item->managed && item->desiredHidden);
    const bool hasTarget = !item->target.empty();
    // The list can be rebuilt while the menu is open, because a scan may finish
    // and replace model items and rows; remember the shortcut, not a pointer.
    const std::wstring key = item->key;
    const std::wstring target = item->target;

    HMENU menu = CreatePopupMenu();
    int defaultCommand = 1301;
    if (multi)
    {
        const std::wstring count = std::to_wstring(total);
        if (mixed)
        {
            AppendMenuW(menu, MF_STRING, 1304, i18n::Tf(L"menu.invertSelected", {count}).c_str());
            defaultCommand = 1304;
        }
        if (!allHidden) AppendMenuW(menu, MF_STRING, 1301, i18n::Tf(L"menu.hideSelected", {count}).c_str());
        if (!allShown) AppendMenuW(menu, MF_STRING, 1305, i18n::Tf(L"menu.showSelected", {count}).c_str());
        if (allShown) defaultCommand = 1301;
        else if (allHidden) defaultCommand = 1305;
    }
    else
    {
        AppendMenuW(menu, MF_STRING, 1301, willHide ? i18n::T(L"menu.hide") : i18n::T(L"menu.show"));
    }
    // The primary command is the menu default, which renders bold.
    SetMenuDefaultItem(menu, defaultCommand, FALSE);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    // Opening one location for N selected rows would be noise: greyed out.
    AppendMenuW(menu, MF_STRING | (multi ? MF_GRAYED : 0), 1302, i18n::T(L"menu.open_shortcut"));
    AppendMenuW(menu, MF_STRING | ((!multi && hasTarget) ? 0 : MF_GRAYED), 1303, i18n::T(L"menu.open_target"));

    POINT point{};
    if (fromKeyboard)
    {
        // Anchor to the focused row rather than wherever the pointer is.
        Layout layout = ComputeLayout();
        float top = layout.list.top + 8.0f;
        for (const Entry& entry : entries_)
        {
            if (entry.header || entry.value != focusRow_) continue;
            top = layout.list.top + entry.top - scroll_;
            break;
        }
        point.x = static_cast<LONG>(layout.list.left * scale_);
        point.y = static_cast<LONG>(top * scale_);
        ClientToScreen(hwnd_, &point);
    }
    else
    {
        GetCursorPos(&point);
    }
    SetForegroundWindow(hwnd_);
    int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    PostMessage(hwnd_, WM_NULL, 0, 0);

    switch (command)
    {
    case 1301:
    case 1302:
    case 1303:
    case 1304:
    case 1305:
    {
        if (multi && (command == 1301 || command == 1304 || command == 1305))
        {
            // The bulk command over the selection captured when the menu opened.
            // Look each key up again: the model may have been rebuilt meanwhile.
            std::vector<int> itemIndices;
            for (const std::wstring& wanted : selection)
            {
                for (int i = 0; i < static_cast<int>(model_->items.size()); ++i)
                {
                    if (model_->items[i].key == wanted)
                    {
                        itemIndices.push_back(i);
                        break;
                    }
                }
            }
            if (!itemIndices.empty())
            {
                if (command == 1304)
                {
                    if (callbacks.invertItems) callbacks.invertItems(itemIndices);
                }
                else if (callbacks.toggleItems)
                {
                    callbacks.toggleItems(itemIndices, command == 1301);  // 1301 hide, 1305 show
                }
            }
            break;
        }
        // Find the shortcut again: the model may have been rebuilt meanwhile.
        int itemIndex = -1;
        for (int i = 0; i < static_cast<int>(model_->items.size()); ++i)
        {
            if (model_->items[i].key == key)
            {
                itemIndex = i;
                break;
            }
        }
        if (command == 1301)
        {
            if (itemIndex >= 0 && callbacks.toggleItem) callbacks.toggleItem(itemIndex, willHide);
        }
        else if (command == 1302)
        {
            if (itemIndex >= 0 && callbacks.openLocation) callbacks.openLocation(itemIndex);
        }
        else if (!target.empty())
        {
            std::wstring arguments = L"/select,\"" + target + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
        }
        break;
    }
    default:
        break;
    }
}

void MainWindow::ShowSearchMenu()
{
    const bool hasSelection = HasSelection();
    const bool hasText = !query_.empty();
    const bool canPaste = IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE;

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (hasSelection ? 0 : MF_GRAYED), 1201, i18n::T(L"edit.cut"));
    AppendMenuW(menu, MF_STRING | ((hasSelection || hasText) ? 0 : MF_GRAYED), 1202, i18n::T(L"edit.copy"));
    AppendMenuW(menu, MF_STRING | (canPaste ? 0 : MF_GRAYED), 1203, i18n::T(L"edit.paste"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (hasText ? 0 : MF_GRAYED), 1204, i18n::T(L"edit.select_all"));
    AppendMenuW(menu, MF_STRING | (hasText ? 0 : MF_GRAYED), 1205, i18n::T(L"edit.clear"));

    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(hwnd_);
    int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    PostMessage(hwnd_, WM_NULL, 0, 0);

    switch (command)
    {
    case 1201:
        CopySelection(true);
        break;
    case 1202:
        CopySelection(false);
        break;
    case 1203:
        PasteFromClipboard();
        break;
    case 1204:
        anchor_ = 0;
        caret_ = query_.size();
        Invalidate();
        break;
    case 1205:
        query_.clear();
        caret_ = anchor_ = 0;
        UpdateQuery();
        break;
    default:
        break;
    }
}
void MainWindow::SetPreviewFocus(int index)
{
    if (index < 0) index = 0;
    if (index > static_cast<int>(FocusTarget::About)) index = static_cast<int>(FocusTarget::About);
    SetFocusTarget(static_cast<FocusTarget>(index));
    focusRingVisible_ = true;
    Invalidate();
}

void MainWindow::SetPreviewQuery(const std::wstring& text)
{
    query_ = text.size() > kMaxQueryLength ? text.substr(0, kMaxQueryLength) : text;
    anchor_ = 0;
    caret_ = text.size();
    searchFocused_ = true;
    caretVisible_ = true;
    UpdateQuery();
}
const wchar_t* MainWindow::StateWord(const ShortcutItem& item) const
{
    return (item.managed && item.desiredHidden)
               ? i18n::T(L"a11y.state.hidden")
               : (item.hiddenOnDisk ? i18n::T(L"a11y.state.external") : i18n::T(L"a11y.state.visible"));
}

void MainWindow::PublishAccessibility(const Layout& layout)
{
    if (!hwnd_) return;

    POINT origin{0, 0};
    ClientToScreen(hwnd_, &origin);
    auto toScreen = [&](const D2D1_RECT_F& rect) {
        RECT out{};
        out.left = origin.x + static_cast<LONG>(rect.left * scale_);
        out.top = origin.y + static_cast<LONG>(rect.top * scale_);
        out.right = origin.x + static_cast<LONG>(rect.right * scale_);
        out.bottom = origin.y + static_cast<LONG>(rect.bottom * scale_);
        return out;
    };

    std::vector<a11y::SnapshotElement> elements;

    a11y::SnapshotElement root;
    root.id = a11y::Element::Root;
    root.name = i18n::T(L"a11y.app");
    root.bounds = toScreen(Rect(0.0f, 0.0f, static_cast<float>(clientWidth_) / scale_,
                                static_cast<float>(clientHeight_) / scale_));
    root.controlType = UIA_WindowControlTypeId;
    root.focusable = false;
    root.focused = false;
    elements.push_back(root);

    auto add = [&](a11y::Element id, const wchar_t* name, const D2D1_RECT_F& rect, int controlType,
                   bool focused) {
        a11y::SnapshotElement element;
        element.id = id;
        element.name = name;
        element.bounds = toScreen(rect);
        element.controlType = controlType;
        element.focused = focused;
        elements.push_back(std::move(element));
    };

    add(a11y::Element::Search, i18n::T(L"a11y.search"), layout.search, UIA_EditControlTypeId,
        focus_ == FocusTarget::Search);
    {
        // The funnel button. Its HelpText names the filter that is in effect.
        a11y::SnapshotElement filterButton;
        filterButton.id = a11y::Element::FilterButton;
        filterButton.name = i18n::T(L"filter.title");
        filterButton.help = i18n::T(FilterLabelKey(model_ ? model_->filter : FilterMode::None));
        filterButton.bounds = toScreen(layout.filterButton);
        filterButton.controlType = UIA_ButtonControlTypeId;
        filterButton.focused = focus_ == FocusTarget::Filter;
        elements.push_back(std::move(filterButton));
    }
    add(a11y::Element::Rescan, i18n::T(L"a11y.rescan"), layout.rescan, UIA_ButtonControlTypeId,
        focus_ == FocusTarget::Rescan);
    add(a11y::Element::RestoreAll, i18n::T(L"a11y.restoreAll"), layout.restoreAll, UIA_ButtonControlTypeId,
        focus_ == FocusTarget::RestoreAll);

    D2D1_RECT_F groupAction{0.0f, 0.0f, 0.0f, 0.0f};
    if (HideActionRect(groupAction))
    {
        // The action follows the filter: 卸载类's hide-all button or 已隐藏's
        // restore button, with the name that goes with what it will do.
        const std::wstring actionName = GroupActionAccessibleName();
        add(a11y::Element::HideUninstall, actionName.c_str(), groupAction, UIA_ButtonControlTypeId,
            focus_ == FocusTarget::HideUninstall);
    }

    add(a11y::Element::Autostart, i18n::T(L"a11y.autostart"), layout.autostartCombo,
        UIA_ComboBoxControlTypeId, focus_ == FocusTarget::Autostart);
    add(a11y::Element::Language, i18n::T(L"a11y.language"), layout.language, UIA_ComboBoxControlTypeId,
        focus_ == FocusTarget::Language);
    add(a11y::Element::About, i18n::T(L"a11y.about"), layout.aboutButton, UIA_ButtonControlTypeId,
        focus_ == FocusTarget::About);

    if (aboutOpen_)
    {
        // Only the dialog is exposed while it is open; the window behind it is
        // not reachable.
        elements.clear();
        elements.push_back(root);

        const D2D1_RECT_F card = layout.dialogCard;

        a11y::SnapshotElement dialog;
        dialog.id = a11y::Element::Dialog;
        // One utterance on entry: the page name and its body. A focused element
        // whose HasKeyboardFocus is false is ignored by screen readers, so this
        // one has to own the focus.
        dialog.name = std::wstring(i18n::T(L"a11y.aboutDialog")) + L"\u3002" + i18n::T(L"a11y.aboutBody");
        dialog.bounds = toScreen(card);
        dialog.controlType = UIA_PaneControlTypeId;
        dialog.focused = !aboutTabbed_;
        elements.push_back(dialog);

        a11y::SnapshotElement body;
        body.id = a11y::Element::DialogText;
        body.name = i18n::T(L"a11y.aboutBody");
        body.bounds = toScreen(Rect(card.left + kPad, card.top + 60.0f, card.right - kPad, card.top + 140.0f));
        body.controlType = UIA_TextControlTypeId;
        body.focusable = true;
        body.focused = false;
        elements.push_back(body);

        a11y::SnapshotElement link;
        link.id = a11y::Element::DialogLink;
        link.name = i18n::T(L"a11y.aboutLink");
        link.bounds = toScreen(Rect(card.left + kPad, card.top + 118.0f, card.right - kPad, card.top + 162.0f));
        link.controlType = UIA_HyperlinkControlTypeId;
        link.focusable = true;
        link.focused = aboutTabbed_ && aboutFocusLink_;
        elements.push_back(link);

        a11y::SnapshotElement ok;
        ok.id = a11y::Element::DialogOk;
        ok.name = i18n::T(L"about.ok");
        ok.bounds = toScreen(layout.dialogOk);
        ok.controlType = UIA_ButtonControlTypeId;
        ok.focused = aboutTabbed_ && !aboutFocusLink_;
        elements.push_back(ok);

        a11y::Publish(elements);
        if (!publishedAbout_)
        {
            publishedAbout_ = true;
            a11y::NotifyFocus(a11y::Element::Dialog);
        }
        return;
    }

    if (filterMenuOpen_)
    {
        // Only the flyout is exposed while it is open: a modal focus scope like the
        // About card. Element::Dialog doubles as the "筛选" pane here.
        elements.clear();
        elements.push_back(root);
        const FilterMenuGeometry menu = ComputeFilterMenu();

        a11y::SnapshotElement pane;
        pane.id = a11y::Element::Dialog;
        pane.name = i18n::T(L"filter.title");
        pane.bounds = toScreen(menu.card);
        pane.controlType = UIA_PaneControlTypeId;
        pane.focused = false;
        elements.push_back(pane);

        for (int i = 0; i < kFilterOptionCount; ++i)
        {
            a11y::SnapshotElement radio;
            radio.id = FilterRadioElement(i);
            radio.name = i18n::T(FilterLabelKey(kFilterModes[i]));
            radio.bounds = toScreen(menu.items[i]);
            radio.controlType = UIA_RadioButtonControlTypeId;
            radio.selected = model_ && model_->filter == kFilterModes[i];
            radio.focused = filterMenuFocus_ == i;
            elements.push_back(std::move(radio));
        }

        a11y::Publish(elements);
        return;
    }

    if (publishedAbout_)
    {
        publishedAbout_ = false;
        a11y::NotifyFocus(a11y::Element::About);
    }

    const bool listEmpty = !model_ || model_->RowCount() == 0;
    std::wstring listName = i18n::T(L"a11y.list");
    if (listEmpty && focus_ == FocusTarget::List)
    {
        listName = query_.empty() ? i18n::T(L"status.empty") : i18n::Tf(L"empty.search", {query_});
    }
    // An empty list must not announce itself as a list: a screen reader enters
    // it looking for items, finds none and says nothing. With no items the
    // control is just the sentence it displays.
    add(a11y::Element::List, listName.c_str(), layout.list,
        listEmpty ? UIA_TextControlTypeId : UIA_ListControlTypeId, listEmpty && focus_ == FocusTarget::List);

    if (HasSelectionCheck())
    {
        // The footer tri-state checkbox as a real checkbox element. Its TogglePattern
        // state (exposed by the provider) lets a screen reader say checked /
        // unchecked / mixed; the name is the "N selected" text.
        int selectedCount = 0;
        int hiddenCount = 0;
        for (int row = 0; row < model_->RowCount(); ++row)
        {
            const ShortcutItem* item = model_->At(row);
            if (!item || selectedKeys_.count(item->key) == 0) continue;
            ++selectedCount;
            if (item->managed && item->desiredHidden) ++hiddenCount;
        }
        const std::wstring countText = std::to_wstring(selectedCount);
        a11y::SnapshotElement checkElement;
        checkElement.id = a11y::Element::SelectionCheck;
        checkElement.name = i18n::Tf(L"status.selected", {countText});
        // What a click (or Toggle) will do: mixed goes to checked = hide all.
        checkElement.help = i18n::Tf(hiddenCount == selectedCount ? L"menu.showSelected" : L"menu.hideSelected",
                                     {countText});
        checkElement.bounds = toScreen(layout.footerCheck);
        checkElement.controlType = UIA_CheckBoxControlTypeId;
        checkElement.focusable = true;
        checkElement.focused = focus_ == FocusTarget::SelectionCheck;
        checkElement.toggleState = hiddenCount == selectedCount ? 1 : (hiddenCount == 0 ? 0 : 2);
        elements.push_back(std::move(checkElement));
    }

    // The focused row is its own UIA element; materialising all 300+ rows would
    // make the tree far too heavy, so only the current one exists.
    const ShortcutItem* row = (model_ && focus_ == FocusTarget::List) ? model_->At(focusRow_) : nullptr;
    if (row)
    {
        const wchar_t* state = StateWord(*row);

        // Always name the group: the snapshot is rebuilt on every repaint, so a
        // one-shot group would be gone by the time a screen reader asks.
        // The group follows the shortest, most useful part — the shortcut's own
        // name — and then the state: "{name}, {group}, {state}". Hearing the group
        // first delayed the name; the group comes from the same GroupLabel the
        // visible header paints, so a regrouping is spoken correctly next read.
        const std::wstring group = GroupLabel(model_->GroupOfRow(focusRow_));
        std::wstring rowName = i18n::Tf(L"a11y.rowGrouped", {row->displayName, group, state});

        D2D1_RECT_F rowRect = layout.list;
        for (const Entry& entry : entries_)
        {
            if (entry.header || entry.value != focusRow_) continue;
            float top = layout.list.top + entry.top - scroll_;
            rowRect = Rect(layout.list.left, top, layout.list.right, top + entry.height);
            break;
        }

        a11y::SnapshotElement rowElement;
        rowElement.id = a11y::Element::ListRow;
        rowElement.name = rowName;
        rowElement.help = row->scope == ShortcutScope::Machine
                              ? std::wstring(i18n::T(L"group.allUsers")) + L": " + row->path
                              : row->path;
        rowElement.bounds = toScreen(rowRect);
        rowElement.controlType = UIA_ListItemControlTypeId;
        rowElement.focused = true;
        rowElement.selected = IsSelectedRow(focusRow_);
        // Stable per shortcut, so the runtime id changes when the row changes.
        rowElement.identity = static_cast<long long>(std::hash<std::wstring>{}(row->path) & 0x7FFFFFFF);
        rowElement.positionInSet = focusRow_ + 1;
        rowElement.sizeOfSet = model_->RowCount();
        elements.push_back(std::move(rowElement));
    }

    a11y::Publish(elements);
}

void MainWindow::AnnounceFocus()
{
    if (!hwnd_) return;

    a11y::Element element = a11y::Element::Root;
    switch (focus_)
    {
    case FocusTarget::Search: element = a11y::Element::Search; break;
    case FocusTarget::List: element = a11y::Element::ListRow; break;
    case FocusTarget::Rescan: element = a11y::Element::Rescan; break;
    case FocusTarget::RestoreAll: element = a11y::Element::RestoreAll; break;
    case FocusTarget::HideUninstall: element = a11y::Element::HideUninstall; break;
    case FocusTarget::Autostart: element = a11y::Element::Autostart; break;
    case FocusTarget::Language: element = a11y::Element::Language; break;
    case FocusTarget::About: element = a11y::Element::About; break;
    case FocusTarget::SelectionCheck: element = a11y::Element::SelectionCheck; break;
    case FocusTarget::Filter: element = a11y::Element::FilterButton; break;
    }

    // Refresh the snapshot first so the provider reports the new focused flag
    // and, for the list, the new row text.
    PublishAccessibility(ComputeLayout());
    a11y::NotifyFocus(element);

    // An empty result list has no items for a screen reader to land on, so the
    // focus event alone produces silence. Announce the message directly.
    if (focus_ == FocusTarget::List && (!model_ || model_->RowCount() == 0))
    {
        // Spoken wording differs from the on-screen text on purpose.
        a11y::Notify(query_.empty() ? i18n::T(L"a11y.emptyList")
                                    : i18n::Tf(L"a11y.emptySearch", {query_}));
    }
}
void MainWindow::Announce(const std::wstring& text)
{
    a11y::Notify(text);
}
