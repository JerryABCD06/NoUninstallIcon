// Minimal UI Automation provider so Narrator can read the custom-drawn window.
// The provider never touches the window; it reads an immutable snapshot that the
// UI thread publishes after each layout pass.
#pragma once

#include "common.h"

namespace a11y {

// UIA Toggle() on the footer checkbox posts this to the window; the UI thread
// then runs the same toggle a click would.
constexpr UINT kMessageToggleSelection = WM_APP + 61;
// UIA SelectionItemPattern's Select / AddToSelection / RemoveFromSelection on the
// focused row: wParam is a SelectionAction, handled on the UI thread.
constexpr UINT kMessageSelectionAction = WM_APP + 62;
enum class SelectionAction : WPARAM { Select = 1, Add = 2, Remove = 3 };
// UIA SelectionItemPattern.Select() on a filter radio: wParam = radio index + 1
// (0 不筛选, 1 已隐藏, 2 卸载类, 3 用户). The UI thread applies that filter.
constexpr UINT kMessageFilterSelect = WM_APP + 63;

enum class Element
{
    Root = 0,
    Search,
    Rescan,
    RestoreAll,
    HideUninstall,
    Autostart,
    Language,
    About,
    List,
    ListRow,
    SelectionCheck,  // the footer tri-state checkbox (only while multi-selecting)
    FilterButton,    // the funnel button in the toolbar
    Dialog,
    DialogText,
    DialogLink,
    DialogOk,
    // The filter flyout (only published while it is open). These live in the
    // dialog-children index range; Element::Dialog is reused as its pane.
    FilterNone,
    FilterHidden,
    FilterUninstall,
    FilterUser,
};

struct SnapshotElement
{
    Element id = Element::Root;
    std::wstring name;
    std::wstring help;
    std::wstring value;
    RECT bounds{};  // screen coordinates, physical pixels
    int controlType = 0;
    bool enabled = true;
    bool focusable = true;
    bool focused = false;
    bool offscreen = false;
    long long identity = 0;  // non-zero makes the runtime id unique per row
    int positionInSet = 0;
    int sizeOfSet = 0;
    // TogglePattern state for a checkbox element: -1 = the pattern is not offered,
    // 0 = off, 1 = on, 2 = indeterminate (the same values as the UIA ToggleState).
    int toggleState = -1;
    // SelectionItemPattern.IsSelected for a ListItem. The row's hidden state is
    // part of its name (a11y.rowGrouped) whether or not anything is selected.
    bool selected = false;
};

void Install(HWND hwnd);
void Uninstall();

// Called from the UI thread after layout.
void Publish(const std::vector<SnapshotElement>& elements);

// Raises UIA_AutomationFocusChangedEventId for the element.
void NotifyFocus(Element element);
// The focused ListRow's SelectionItemPattern.IsSelected flipped: raise the
// property-changed event and ElementAddedToSelection / ElementRemovedFromSelection.
void NotifySelectionItem(bool wasSelected, bool nowSelected);
void Notify(const std::wstring& text);

LRESULT HandleGetObject(HWND hwnd, WPARAM wparam, LPARAM lparam);

}  // namespace a11y
