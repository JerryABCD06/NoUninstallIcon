#include "a11y.h"

#include "util.h"

#include <uiautomation.h>

namespace a11y {
namespace {

std::mutex gMutex;
std::vector<SnapshotElement> gElements;
HWND gHwnd = nullptr;

bool Find(Element id, SnapshotElement& out)
{
    std::lock_guard<std::mutex> guard(gMutex);
    for (const auto& element : gElements)
    {
        if (element.id == id)
        {
            out = element;
            return true;
        }
    }
    return false;
}

// The filter flyout's four radio buttons (Element::FilterNone .. FilterUser).
bool IsFilterRadio(Element id)
{
    const int value = static_cast<int>(id);
    return value >= static_cast<int>(Element::FilterNone) && value <= static_cast<int>(Element::FilterUser);
}

int FilterRadioIndex(Element id)
{
    return static_cast<int>(id) - static_cast<int>(Element::FilterNone);  // 0 = 不筛选
}

class Provider final : public IRawElementProviderSimple,
                       public IRawElementProviderFragment,
                       public IRawElementProviderFragmentRoot,
                       public IToggleProvider,
                       public ISelectionItemProvider
{
public:
    explicit Provider(Element id) : id_(id) {}
    virtual ~Provider() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
    {
        if (!object) return E_INVALIDARG;
        *object = nullptr;

        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple))
            *object = static_cast<IRawElementProviderSimple*>(this);
        else if (riid == __uuidof(IRawElementProviderFragment))
            *object = static_cast<IRawElementProviderFragment*>(this);
        else if (riid == __uuidof(IRawElementProviderFragmentRoot))
        {
            if (id_ != Element::Root) return E_NOINTERFACE;
            *object = static_cast<IRawElementProviderFragmentRoot*>(this);
        }
        else if (riid == __uuidof(IToggleProvider) && id_ == Element::SelectionCheck)
        {
            *object = static_cast<IToggleProvider*>(this);
        }
        else if (riid == __uuidof(ISelectionItemProvider) && (id_ == Element::ListRow || IsFilterRadio(id_)))
        {
            *object = static_cast<ISelectionItemProvider*>(this);
        }
        else
            return E_NOINTERFACE;

        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refCount_); }

    ULONG STDMETHODCALLTYPE Release() override
    {
        LONG count = InterlockedDecrement(&refCount_);
        if (count == 0) delete this;
        return static_cast<ULONG>(count);
    }

    // IRawElementProviderSimple
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = ProviderOptions_ServerSideProvider;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID patternId, IUnknown** retVal) override
    {
        if (retVal) *retVal = nullptr;
        if (!retVal) return S_OK;
        if (patternId == UIA_TogglePatternId && id_ == Element::SelectionCheck)
        {
            *retVal = static_cast<IToggleProvider*>(this);
            AddRef();
        }
        else if (patternId == UIA_SelectionItemPatternId && (id_ == Element::ListRow || IsFilterRadio(id_)))
        {
            *retVal = static_cast<ISelectionItemProvider*>(this);
            AddRef();
        }
        return S_OK;
    }

    // ISelectionItemProvider: the focused row (the only row materialised in the
    // tree). IsSelected is read from the snapshot; the actions post to the UI
    // thread so they run the same selection helpers as Ctrl+Space / Ctrl+click.
    HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = FALSE;
        SnapshotElement element;
        if (Find(id_, element)) *retVal = element.selected ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Select() override
    {
        if (IsFilterRadio(id_))
        {
            // A radio's action: the UI thread applies that filter (and closes the flyout).
            if (gHwnd) PostMessageW(gHwnd, kMessageFilterSelect, static_cast<WPARAM>(FilterRadioIndex(id_) + 1), 0);
            return S_OK;
        }
        return RequestSelection(SelectionAction::Select);
    }

    HRESULT STDMETHODCALLTYPE AddToSelection() override
    {
        if (IsFilterRadio(id_)) return S_OK;  // radios are single choice: Select is the action
        return RequestSelection(SelectionAction::Add);
    }

    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override
    {
        if (IsFilterRadio(id_)) return S_OK;
        return RequestSelection(SelectionAction::Remove);
    }

    HRESULT STDMETHODCALLTYPE get_SelectionContainer(IRawElementProviderSimple** retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = nullptr;
        if (id_ != Element::ListRow && !IsFilterRadio(id_)) return S_OK;
        Provider* container = new (std::nothrow) Provider(id_ == Element::ListRow ? Element::List : Element::Dialog);
        if (!container) return E_OUTOFMEMORY;
        *retVal = static_cast<IRawElementProviderSimple*>(container);
        return S_OK;
    }

private:
    HRESULT RequestSelection(SelectionAction action)
    {
        if (id_ != Element::ListRow || !gHwnd) return S_OK;
        PostMessageW(gHwnd, kMessageSelectionAction, static_cast<WPARAM>(action), 0);
        return S_OK;
    }

public:

    // IToggleProvider: the footer tri-state checkbox. Screen readers use it to
    // say checked / unchecked / mixed and to offer the toggle action.
    HRESULT STDMETHODCALLTYPE Toggle() override
    {
        if (id_ != Element::SelectionCheck || !gHwnd) return S_OK;
        PostMessageW(gHwnd, kMessageToggleSelection, 0, 0);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = ToggleState_Off;
        SnapshotElement element;
        if (!Find(id_, element)) return S_OK;
        if (element.toggleState == 1) *retVal = ToggleState_On;
        else if (element.toggleState == 2) *retVal = ToggleState_Indeterminate;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId, VARIANT* retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        VariantInit(retVal);

        SnapshotElement element;
        const bool found = Find(id_, element);

        switch (propertyId)
        {
        case UIA_NamePropertyId:
            retVal->vt = VT_BSTR;
            retVal->bstrVal = SysAllocString(found ? element.name.c_str() : L"");
            return S_OK;
        case UIA_HelpTextPropertyId:
            retVal->vt = VT_BSTR;
            retVal->bstrVal = SysAllocString(found ? element.help.c_str() : L"");
            return S_OK;
        case UIA_ValueValuePropertyId:
            retVal->vt = VT_BSTR;
            retVal->bstrVal = SysAllocString(found ? element.value.c_str() : L"");
            return S_OK;
        case UIA_ControlTypePropertyId:
            retVal->vt = VT_I4;
            retVal->lVal = found ? element.controlType : UIA_CustomControlTypeId;
            return S_OK;
        case UIA_IsEnabledPropertyId:
            retVal->vt = VT_BOOL;
            retVal->boolVal = (found && element.enabled) ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_SelectionItemIsSelectedPropertyId:
            retVal->vt = VT_BOOL;
            retVal->boolVal = (found && element.selected) ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_IsKeyboardFocusablePropertyId:
            retVal->vt = VT_BOOL;
            retVal->boolVal = (found && element.focusable) ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_HasKeyboardFocusPropertyId:
            retVal->vt = VT_BOOL;
            retVal->boolVal = (found && element.focused) ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
        case UIA_IsOffscreenPropertyId:
        case UIA_IsPasswordPropertyId:
            retVal->vt = VT_BOOL;
            retVal->boolVal = (propertyId == UIA_IsOffscreenPropertyId)
                                  ? ((found && element.offscreen) ? VARIANT_TRUE : VARIANT_FALSE)
                                  : ((propertyId == UIA_IsPasswordPropertyId) ? VARIANT_FALSE : VARIANT_TRUE);
            return S_OK;
        case UIA_BoundingRectanglePropertyId:
        {
            double values[4] = {0.0, 0.0, 0.0, 0.0};
            if (found)
            {
                values[0] = static_cast<double>(element.bounds.left);
                values[1] = static_cast<double>(element.bounds.top);
                values[2] = static_cast<double>(element.bounds.right - element.bounds.left);
                values[3] = static_cast<double>(element.bounds.bottom - element.bounds.top);
            }
            retVal->vt = VT_R8 | VT_ARRAY;
            SAFEARRAY* array = SafeArrayCreateVector(VT_R8, 0, 4);
            if (!array) return E_OUTOFMEMORY;
            void* data = nullptr;
            SafeArrayAccessData(array, &data);
            memcpy(data, values, sizeof(values));
            SafeArrayUnaccessData(array);
            retVal->parray = array;
            return S_OK;
        }
        case UIA_PositionInSetPropertyId:
            retVal->vt = VT_I4;
            retVal->lVal = found ? element.positionInSet : 0;
            return S_OK;
        case UIA_SizeOfSetPropertyId:
            retVal->vt = VT_I4;
            retVal->lVal = found ? element.sizeOfSet : 0;
            return S_OK;
        case UIA_AutomationIdPropertyId:
        {
            wchar_t buffer[16]{};
            swprintf_s(buffer, L"elem%d", static_cast<int>(id_));
            retVal->vt = VT_BSTR;
            retVal->bstrVal = SysAllocString(buffer);
            return S_OK;
        }
        case UIA_ClassNamePropertyId:
            retVal->vt = VT_BSTR;
            retVal->bstrVal = SysAllocString(L"NoUninstallIcon");
            return S_OK;
        case UIA_FrameworkIdPropertyId:
            retVal->vt = VT_BSTR;
            retVal->bstrVal = SysAllocString(L"Win32");
            return S_OK;
        default:
            break;
        }

        IUnknown* notSupported = nullptr;
        if (SUCCEEDED(UiaGetReservedNotSupportedValue(&notSupported)) && notSupported)
        {
            // Ownership of the reference transfers to the VARIANT.
            retVal->vt = VT_UNKNOWN;
            retVal->punkVal = notSupported;
            return S_OK;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = nullptr;
        if (id_ != Element::Root || !gHwnd) return S_OK;
        return UiaHostProviderFromHwnd(gHwnd, retVal);
    }

    // IRawElementProviderFragment
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction,
                                       IRawElementProviderFragment** retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = nullptr;

        const int index = static_cast<int>(id_);
        const int lastRootChild = static_cast<int>(Element::Dialog);
        const int firstDialogChild = static_cast<int>(Element::DialogText);
        const int lastDialogChild = static_cast<int>(Element::FilterUser);
        int target = -1;

        // Skip ids that are not in the published snapshot: an action button can
        // be scrolled out of view, and a nameless ghost element would confuse
        // the screen reader.
        // One lock acquisition per call: taking the mutex inside a loop that
        // UIA may call back into is a needless contention point.
        std::vector<int> present;
        {
            std::lock_guard<std::mutex> guard(gMutex);
            present.reserve(gElements.size());
            for (const auto& element : gElements) present.push_back(static_cast<int>(element.id));
        }
        auto exists = [&present](int value) {
            return std::find(present.begin(), present.end(), value) != present.end();
        };
        // ListRow is a child of List, never a root-level sibling. Root loops skip
        // its id: otherwise the walker meets the row once as List's child and again
        // as a root child (twice), and everything after its id in the enum (the
        // filter button) gets duplicated the same way.
        auto isRootChildId = [](int value) { return value != static_cast<int>(Element::ListRow); };

        switch (direction)
        {
        case NavigateDirection_Parent:
            if (index == static_cast<int>(Element::ListRow))
                target = static_cast<int>(Element::List);
            else if (index >= firstDialogChild && index <= lastDialogChild)
                target = static_cast<int>(Element::Dialog);
            else if (index == 0)
                target = -1;
            else
                target = 0;
            break;
        case NavigateDirection_FirstChild:
            if (index == 0)
            {
                for (int i = 1; i <= lastRootChild && target < 0; ++i)
                    if (exists(i) && isRootChildId(i)) target = i;
            }
            else if (index == static_cast<int>(Element::List) && exists(static_cast<int>(Element::ListRow)))
            {
                target = static_cast<int>(Element::ListRow);
            }
            else if (index == static_cast<int>(Element::Dialog))
            {
                for (int i = firstDialogChild; i <= lastDialogChild && target < 0; ++i)
                    if (exists(i)) target = i;
            }
            break;
        case NavigateDirection_LastChild:
            if (index == 0)
            {
                for (int i = lastRootChild; i >= 1 && target < 0; --i)
                    if (exists(i) && isRootChildId(i)) target = i;
            }
            else if (index == static_cast<int>(Element::List) && exists(static_cast<int>(Element::ListRow)))
            {
                target = static_cast<int>(Element::ListRow);
            }
            else if (index == static_cast<int>(Element::Dialog))
            {
                for (int i = lastDialogChild; i >= firstDialogChild && target < 0; --i)
                    if (exists(i)) target = i;
            }
            break;
        case NavigateDirection_NextSibling:
            if (index >= firstDialogChild && index < lastDialogChild)
            {
                for (int i = index + 1; i <= lastDialogChild && target < 0; ++i)
                    if (exists(i)) target = i;
            }
            else if (index > 0 && index < lastRootChild && index != static_cast<int>(Element::ListRow))
            {
                for (int sibling = index + 1; sibling <= lastRootChild && target < 0; ++sibling)
                    if (exists(sibling) && isRootChildId(sibling)) target = sibling;
            }
            break;
        case NavigateDirection_PreviousSibling:
            if (index > firstDialogChild && index <= lastDialogChild)
            {
                for (int i = index - 1; i >= firstDialogChild && target < 0; --i)
                    if (exists(i)) target = i;
            }
            else if (index > 1 && index <= lastRootChild && index != static_cast<int>(Element::ListRow))
            {
                for (int sibling = index - 1; sibling >= 1 && target < 0; --sibling)
                    if (exists(sibling) && isRootChildId(sibling)) target = sibling;
            }
            break;
        default:
            break;
        }

        if (target < 0) return S_OK;
        *retVal = new (std::nothrow) Provider(static_cast<Element>(target));
        if (!*retVal) return E_OUTOFMEMORY;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** retVal) override
    {
        if (!retVal) return E_INVALIDARG;

        SnapshotElement element;
        const bool found = Find(id_, element);
        const bool hasIdentity = found && element.identity != 0;

        // Each row must have its own runtime id, otherwise a screen reader sees
        // "focus moved to the element that already had focus" and stays silent.
        *retVal = SafeArrayCreateVector(VT_I4, 0, hasIdentity ? 4 : 3);
        if (!*retVal) return E_OUTOFMEMORY;

        int values[4];
        values[0] = UiaAppendRuntimeId;
        values[1] = static_cast<int>(reinterpret_cast<INT_PTR>(gHwnd));
        values[2] = static_cast<int>(id_);
        values[3] = hasIdentity ? static_cast<int>(element.identity) : 0;

        LONG length = hasIdentity ? 4 : 3;
        for (LONG i = 0; i < length; ++i) SafeArrayPutElement(*retVal, &i, &values[i]);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        retVal->left = 0.0;
        retVal->top = 0.0;
        retVal->width = 0.0;
        retVal->height = 0.0;

        SnapshotElement element;
        if (!Find(id_, element)) return S_OK;
        retVal->left = static_cast<double>(element.bounds.left);
        retVal->top = static_cast<double>(element.bounds.top);
        retVal->width = static_cast<double>(element.bounds.right - element.bounds.left);
        retVal->height = static_cast<double>(element.bounds.bottom - element.bounds.top);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** retVal) override
    {
        if (retVal) *retVal = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetFocus() override
    {
        if (gHwnd) SetForegroundWindow(gHwnd);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = new (std::nothrow) Provider(Element::Root);
        if (!*retVal) return E_OUTOFMEMORY;
        return S_OK;
    }

    // IRawElementProviderFragmentRoot
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y,
                                                       IRawElementProviderFragment** retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = nullptr;

        std::lock_guard<std::mutex> guard(gMutex);
        for (const auto& element : gElements)
        {
            if (element.id == Element::Root) continue;
            if (x < element.bounds.left || x > element.bounds.right) continue;
            if (y < element.bounds.top || y > element.bounds.bottom) continue;
            *retVal = new (std::nothrow) Provider(element.id);
            return *retVal ? S_OK : E_OUTOFMEMORY;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** retVal) override
    {
        if (!retVal) return E_INVALIDARG;
        *retVal = nullptr;

        Element focused = Element::Root;
        {
            std::lock_guard<std::mutex> guard(gMutex);
            for (const auto& element : gElements)
            {
                if (element.focused)
                {
                    focused = element.id;
                    break;
                }
            }
        }
        *retVal = new (std::nothrow) Provider(focused);
        return *retVal ? S_OK : E_OUTOFMEMORY;
    }

private:
    LONG refCount_ = 1;
    Element id_;
};

}  // namespace

void Install(HWND hwnd) { gHwnd = hwnd; }

void Uninstall()
{
    std::lock_guard<std::mutex> guard(gMutex);
    gElements.clear();
    gHwnd = nullptr;
}

void Publish(const std::vector<SnapshotElement>& elements)
{
    {
        std::lock_guard<std::mutex> guard(gMutex);
        gElements = elements;
    }
    static size_t lastCount = 0;
    if (elements.size() != lastCount)
    {
        lastCount = elements.size();
        LogLineF(L"a11y: published %d elements", static_cast<int>(elements.size()));
    }
}

void Notify(const std::wstring& text)
{
    Provider* provider = new (std::nothrow) Provider(Element::Root);
    if (!provider) return;
    BSTR message = SysAllocString(text.c_str());
    if (message)
    {
        UiaRaiseNotificationEvent(provider, NotificationKind_ActionCompleted,
                                  NotificationProcessing_ImportantMostRecent, message, nullptr);
        SysFreeString(message);
    }
    provider->Release();
}

void NotifyFocus(Element element)
{
    IRawElementProviderSimple* provider = new (std::nothrow) Provider(element);
    if (!provider) return;
    UiaRaiseAutomationEvent(provider, UIA_AutomationFocusChangedEventId);
    provider->Release();
}

void NotifySelectionItem(bool wasSelected, bool nowSelected)
{
    if (wasSelected == nowSelected) return;
    Provider* provider = new (std::nothrow) Provider(Element::ListRow);
    if (!provider) return;

    VARIANT oldValue;
    VariantInit(&oldValue);
    oldValue.vt = VT_BOOL;
    oldValue.boolVal = wasSelected ? VARIANT_TRUE : VARIANT_FALSE;
    VARIANT newValue;
    VariantInit(&newValue);
    newValue.vt = VT_BOOL;
    newValue.boolVal = nowSelected ? VARIANT_TRUE : VARIANT_FALSE;
    UiaRaiseAutomationPropertyChangedEvent(provider, UIA_SelectionItemIsSelectedPropertyId, oldValue, newValue);

    UiaRaiseAutomationEvent(provider, nowSelected ? UIA_SelectionItem_ElementAddedToSelectionEventId
                                                   : UIA_SelectionItem_ElementRemovedFromSelectionEventId);
    provider->Release();
}

LRESULT HandleGetObject(HWND hwnd, WPARAM wparam, LPARAM lparam)
{
    if (static_cast<long>(lparam) != UiaRootObjectId) return 0;

    Provider* provider = new (std::nothrow) Provider(Element::Root);
    if (!provider) return 0;
    LRESULT result = UiaReturnRawElementProvider(hwnd, wparam, lparam, provider);
    provider->Release();
    return result;
}

}  // namespace a11y
