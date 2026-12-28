#include "app.h"
#include "apply.h"
#include "autostart.h"
#include "i18n.h"
#include "session.h"
#include "tray.h"
#include "util.h"

#include <tlhelp32.h>
#include <wtsapi32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <stop_token>
#include <thread>

namespace {

constexpr wchar_t kWndClass[] = L"NoUninstallIcon.Watch";
// A busy watcher may need more than one main-loop period to notice Off and
// finish its pending work. Both the uninstall wait and --stop-watcher use the
// same 10-second window.
constexpr int kWatcherStopWaitTicks = 100;

// Test hook (docs/testing.md): a GUI test can show a real preview window
// without letting startup rewrite or remove the account's sign-in task. Only
// the reconciliation thread is skipped; the session/mode publish still runs.
bool SkipStartupTaskReconcile()
{
    wchar_t value[8]{};
    return GetEnvironmentVariableW(L"NOUI_TEST_SKIP_TASK_RECONCILE", value, ARRAYSIZE(value)) > 0 &&
           value[0] == L'1';
}

// "Active" for the background watcher means this session owns the user's
// attention: connected and not locked. A locked session, a disconnected one
// (fast user switch) or another user's active session makes it false. When a
// query fails, treat the session as active: a transient WTS error must never
// silently disable the watcher.
bool SessionIsActive()
{
    // Test hook (docs/testing.md): NOUI_TEST_SESSION_STATE_FILE points at a file
    // whose first character is '0' (inactive: locked / switched away) or '1'
    // (active). Read on every call so a test can move between states while the
    // watcher runs. A missing or malformed file falls through to the real WTS
    // queries, so a broken fixture cannot silently disable the watcher.
    wchar_t stateFile[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"NOUI_TEST_SESSION_STATE_FILE", stateFile, MAX_PATH) > 0)
    {
        HANDLE file = CreateFileW(stateFile, GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE)
        {
            char state = 0;
            DWORD read = 0;
            const bool got = ReadFile(file, &state, 1, &read, nullptr) && read == 1;
            CloseHandle(file);
            if (got && state == '0') return false;
            if (got && state == '1') return true;
        }
    }

    DWORD sessionId = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId)) return true;

    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSConnectState, &buffer, &bytes) && buffer)
    {
        bool active = true;
        if (bytes >= sizeof(WTS_CONNECTSTATE_CLASS))
            active = *reinterpret_cast<const WTS_CONNECTSTATE_CLASS*>(buffer) == WTSActive;
        WTSFreeMemory(buffer);
        if (!active) return false;
    }

    // A locked session still reports WTSActive; SessionFlags tells them apart.
    buffer = nullptr;
    bytes = 0;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSSessionInfoEx, &buffer, &bytes) && buffer &&
        bytes >= sizeof(WTSINFOEXW))
    {
        const WTSINFOEXW* info = reinterpret_cast<const WTSINFOEXW*>(buffer);
        const bool locked = info->Level == 1 && info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
        WTSFreeMemory(buffer);
        if (locked) return false;
    }
    return true;
}

// The AppData\Local\NoUninstallIcon directories of the OTHER local accounts
// (HKLM ProfileList). Used by the machine-wide cleanup: the current user's own
// records go through Store; the other accounts' records and data have to be
// reached from here.
std::vector<std::wstring> OtherUserDataDirs()
{
    std::vector<std::wstring> dirs;
    // Test hook (docs/testing.md): a semicolon-separated list of data
    // directories that stand in for other accounts, so the profile handling
    // can be exercised without a second account. Only ever set by tests.
    wchar_t overrideList[4096]{};
    if (GetEnvironmentVariableW(L"NOUI_TEST_OTHER_PROFILES", overrideList, ARRAYSIZE(overrideList)) > 0)
    {
        const std::wstring list = overrideList;
        size_t start = 0;
        while (start <= list.size())
        {
            size_t end = list.find(L';', start);
            if (end == std::wstring::npos) end = list.size();
            std::wstring dir = list.substr(start, end - start);
            while (!dir.empty() && (dir.back() == L' ' || dir.back() == L'\t')) dir.pop_back();
            if (!dir.empty() && !EqualsI(dir, GetDataDir())) dirs.push_back(dir);
            start = end + 1;
        }
        return dirs;
    }
    HKEY list = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", 0,
                      KEY_READ, &list) != ERROR_SUCCESS)
        return dirs;
    for (DWORD index = 0;; ++index)
    {
        wchar_t sid[256]{};
        DWORD sidLength = ARRAYSIZE(sid);
        const LONG result = RegEnumKeyExW(list, index, sid, &sidLength, nullptr, nullptr, nullptr, nullptr);
        if (result == ERROR_NO_MORE_ITEMS) break;
        if (result != ERROR_SUCCESS) continue;
        HKEY key = nullptr;
        if (RegOpenKeyExW(list, sid, 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
        wchar_t raw[MAX_PATH * 2]{};
        DWORD bytes = sizeof(raw);
        DWORD type = 0;
        if (RegQueryValueExW(key, L"ProfileImagePath", nullptr, &type, reinterpret_cast<LPBYTE>(raw), &bytes) ==
                ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ))
        {
            std::wstring profile = raw;
            if (type == REG_EXPAND_SZ)
            {
                wchar_t expanded[MAX_PATH * 2]{};
                if (ExpandEnvironmentStringsW(profile.c_str(), expanded, ARRAYSIZE(expanded)) > 0)
                    profile = expanded;
            }
            const std::wstring dir = profile + L"\\AppData\\Local\\" + kAppDataFolder;
            const DWORD attrs = GetFileAttributesW(dir.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) && !EqualsI(dir, GetDataDir()))
                dirs.push_back(dir);
        }
        RegCloseKey(key);
    }
    RegCloseKey(list);
    return dirs;
}

// Portable copies and the NOUI_DATA_DIR test override keep their data in a
// directory of their own: cleanup must stay inside it and inside this account.
bool UsesSelfContainedData()
{
    if (IsPortableMode()) return true;
    wchar_t overridePath[MAX_PATH]{};
    return GetEnvironmentVariableW(L"NOUI_DATA_DIR", overridePath, MAX_PATH) > 0;
}

// A watcher without administrator rights can only manage the signed-in user's
// own shortcuts. That is the normal state of a standard account's sign-in task
// and also of the watcher started from a borrowed-shell session (the process
// token is the administrator's, but the promise made to the user was a
// current-user-only watch).
bool LimitedWatch()
{
    return !IsElevated() || EffectiveUser().borrowed;
}

// Test hook: the background singleton's name, with the optional test suffix.
std::wstring BackgroundMutexName()
{
    return L"Local\\NoUninstallIcon.Background" + TestIpcSuffix();
}

// True when the test hook says where the "other accounts" are.
bool HasTestOtherProfiles()
{
    return GetEnvironmentVariableW(L"NOUI_TEST_OTHER_PROFILES", nullptr, 0) > 0;
}

// The other accounts' user-records.json files, for restoring them.
std::vector<std::wstring> OtherUserRecordFiles()
{
    std::vector<std::wstring> files;
    for (const std::wstring& dir : OtherUserDataDirs())
    {
        const std::wstring file = JoinPath(dir, L"user-records.json");
        // Include a backup-only file too: the reader will then fail loudly instead
        // of treating the account as empty and letting cleanup delete its only copy.
        if (PathFileExistsW(file.c_str()) || PathFileExistsW((file + L".bak").c_str())) files.push_back(file);
    }
    return files;
}

// Stops every other process running this exact executable, in any session.
// The session-local watcher mutex and mode event cannot reach another account's
// session, so the installed machine-wide cleanup needs this before it removes
// tasks and restores shortcuts. Only the installed cleanup calls it; a portable
// copy keeps its own-account boundary by design.
bool TerminateOtherInstances(int& terminated, int& remaining)
{
    terminated = 0;
    remaining = 0;
    const std::wstring selfPath = GetExePath();
    if (selfPath.empty()) return false;
    const DWORD selfPid = GetCurrentProcessId();

    // Another user's high-integrity instance can require this to open and stop.
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
    {
        LUID luid{};
        if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid))
        {
            TOKEN_PRIVILEGES privileges{};
            privileges.PrivilegeCount = 1;
            privileges.Privileges[0].Luid = luid;
            privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            SetLastError(ERROR_SUCCESS);
            if (!AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr) ||
                GetLastError() != ERROR_SUCCESS)
                LogLineF(L"instances: could not enable SeDebugPrivilege (err=%lu)", GetLastError());
        }
        CloseHandle(token);
    }

    const auto collect = [&](std::vector<DWORD>& pids) -> bool {
        pids.clear();
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE)
        {
            LogLineF(L"instances: cannot enumerate processes (err=%lu)", GetLastError());
            return false;
        }
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (!Process32FirstW(snapshot, &entry))
        {
            const DWORD error = GetLastError();
            CloseHandle(snapshot);
            LogLineF(L"instances: process enumeration failed (err=%lu)", error);
            return false;
        }
        do
        {
            if (entry.th32ProcessID == selfPid) continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process) continue;
            wchar_t image[MAX_PATH * 2]{};
            DWORD imageLength = ARRAYSIZE(image);
            const bool same = QueryFullProcessImageNameW(process, 0, image, &imageLength) &&
                              EqualsI(image, selfPath);
            CloseHandle(process);
            if (same) pids.push_back(entry.th32ProcessID);
        } while (Process32NextW(snapshot, &entry));
        CloseHandle(snapshot);
        return true;
    };

    std::vector<DWORD> others;
    if (!collect(others)) return false;
    for (const DWORD pid : others)
    {
        HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (!process)
        {
            LogLineF(L"instances: cannot open other instance %lu (err=%lu)", pid, GetLastError());
            continue;
        }
        if (TerminateProcess(process, 1))
        {
            WaitForSingleObject(process, 3000);
            ++terminated;
            LogLineF(L"instances: stopped other instance %lu", pid);
        }
        else
        {
            LogLineF(L"instances: could not stop instance %lu (err=%lu)", pid, GetLastError());
        }
        CloseHandle(process);
    }

    std::vector<DWORD> left;
    if (!collect(left)) return false;
    remaining = static_cast<int>(left.size());
    if (remaining > 0) LogLineF(L"instances: %d other instance(s) are still running", remaining);
    return remaining == 0;
}
}  // namespace

App::~App()
{
    // The scan thread captures `this`; it must not outlive this object.
    if (scanThread_.joinable()) scanThread_.join();
}

bool App::Initialize(HINSTANCE instance)
{
    instance_ = instance;
    store_.Load();
    i18n::Init(store_.Settings().language);
    LogLineF(L"Data directory: %s%s", GetDataDir().c_str(), IsPortableMode() ? L" (portable)" : L"");
    model_.filter = store_.Settings().filter;  // the funnel menu choice survives a restart
    window_.SetModel(&model_);
    window_.SetAutostartMode(store_.Settings().autostart);
    return true;
}

void App::StartScan()
{
    if (scanning_) return;
    scanning_ = true;
    model_.loading = true;
    model_.statusText.clear();
    window_.SetLoading(true);

    if (scanThread_.joinable()) scanThread_.join();

    scanThread_ = std::thread([this]() {
        auto outcome = std::make_unique<ScanOutcome>();
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ScanStartMenu(*outcome);
        CoUninitialize();

        {
            std::lock_guard<std::mutex> guard(scanMutex_);
            pendingScan_ = std::move(outcome);
        }
        if (window_.Handle()) PostMessageW(window_.Handle(), WM_APP_SCAN_DONE, 0, 0);
    });
}

void App::FinishScan()
{
    std::unique_ptr<ScanOutcome> outcome;
    {
        std::lock_guard<std::mutex> guard(scanMutex_);
        outcome = std::move(pendingScan_);
    }
    scanning_ = false;
    if (!outcome) return;

    model_.items = std::move(outcome->items);
    model_.loading = false;
    MergeRecords();
    window_.ModelChanged();
    LogLineF(L"Scan finished: %d shortcuts", static_cast<int>(model_.items.size()));
}

void App::MergeRecords()
{
    for (auto& item : model_.items)
    {
        StoredRecord* record = store_.Find(item.key);
        if (!record)
        {
            item.managed = false;
            item.desiredHidden = false;
            DWORD orphanAttributes = 0;
            if (ReadAttributes(item.path, orphanAttributes))
                item.hiddenOnDisk = (orphanAttributes & FILE_ATTRIBUTE_HIDDEN) != 0;
            continue;
        }
        item.managed = true;
        item.desiredHidden = record->desiredHidden;
        // The scanner is not the only thing that changes the disk.
        DWORD nowAttributes = 0;
        if (ReadAttributes(item.path, nowAttributes))
            item.hiddenOnDisk = (nowAttributes & FILE_ATTRIBUTE_HIDDEN) != 0;
        record->path = item.path;
    }
}

void App::HandleToggle(int itemIndex, bool hidden, bool undoable)
{
    StateLock stateGuard;  // serialise with the other process
    if (!stateGuard.held())
    {
        LogLine(L"state lock unavailable, leaving the state alone");
        return;
    }
    store_.Load();  // the file, not our memory, is the truth
    MergeRecords();  // and the list has to show what the file now says
    if (itemIndex < 0 || itemIndex >= static_cast<int>(model_.items.size())) return;
    ShortcutItem& item = model_.items[itemIndex];

    DWORD attributes = 0;
    ReadAttributes(item.path, attributes);

    if (hidden)
    {
        StoredRecord* record = store_.Find(item.key);
        bool created = false;
        if (!record)
        {
            record = &store_.Ensure(item.key, item.scope);
            record->path = item.path;
            record->wasHidden = (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
            created = true;

            // Record the intent before touching the file. A crash between the
            // attribute change and the final save then leaves a record that says
            // "not hidden" instead of a hidden shortcut nothing remembers, and
            // the record it does leave carries the original attributes.
            if (!store_.Save())
            {
                store_.Erase(item.key);
                MergeRecords();
                window_.ModelChanged();
                ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
                return;
            }
        }

        ApplyStatus status = SetShortcutHidden(item.path, true);
        if (status == ApplyStatus::Ok)
        {
            record->desiredHidden = true;
            item.managed = true;
            item.desiredHidden = true;
            item.hiddenOnDisk = true;
            last_.keys = {item.key};
            last_.states = {1};
            last_.valid = true;
            NotifyShellItem(item.path);
            if (!store_.Save())
            {
                // The file did not take it, so put the attribute back: a hidden
                // shortcut with no record is exactly what this tool must not leave.
                // If even that fails, keep the record so the shortcut can still be
                // found and released later.
                const bool wasHidden = (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
                const ApplyStatus undone = SetShortcutHidden(item.path, wasHidden);
                const bool stillManaged = (undone != ApplyStatus::Ok);
                if (!stillManaged && created)
                {
                    store_.Erase(item.key);
                    store_.Save();  // the intent record must not outlive the attempt
                }
                item.managed = stillManaged;
                item.desiredHidden = stillManaged;
                item.hiddenOnDisk = stillManaged ? true : wasHidden;
                last_.valid = false;
                NotifyShellItem(item.path);
                MergeRecords();
                window_.ModelChanged();
                ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
                return;
            }
            ShowToast(i18n::Tf(L"toast.hiddenItem", {item.displayName}), undoable, ToastSeverity::Success);
            if (window_.Handle())
                window_.Announce(i18n::Tf(L"a11y.announce.hidden", {item.displayName}));
        }
        else
        {
            if (created)
            {
                store_.Erase(item.key);
                store_.Save();  // the intent record must not outlive the attempt
            }
            ShowToast(i18n::Tf(L"toast.failed", {L"1"}), false, ToastSeverity::Error);
        }
    }
    else
    {
        StoredRecord* record = store_.Find(item.key);
        bool originallyHidden = record && record->wasHidden;
        ApplyStatus status = SetShortcutHidden(item.path, originallyHidden);
        if (status == ApplyStatus::Ok)
        {
            StoredRecord forgotten = record ? *record : StoredRecord{};
            store_.Erase(item.key);
            item.managed = false;
            item.desiredHidden = false;
            item.hiddenOnDisk = originallyHidden;
            last_.keys = {item.key};
            last_.states = {0};
            last_.valid = true;
            NotifyShellItem(item.path);
            if (!store_.Save())
            {
                // The disk still says "hidden", so put the attribute back instead
                // of leaving a visible file that the next apply would hide again.
                if (!forgotten.key.empty())
                {
                    StoredRecord& back = store_.Ensure(forgotten.key, forgotten.scope);
                    back = forgotten;
                }
                SetShortcutHidden(item.path, true);
                NotifyShellItem(item.path);
                last_.valid = false;
                MergeRecords();
                window_.ModelChanged();
                ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
                return;
            }
            // A shortcut that was already hidden before this tool touched it stays
            // hidden; say so instead of letting the user think nothing happened.
            ShowToast(i18n::Tf(originallyHidden ? L"toast.stillHiddenItem" : L"toast.shownItem",
                               {item.displayName}),
                      undoable, originallyHidden ? ToastSeverity::Info : ToastSeverity::Success);
            if (window_.Handle())
                window_.Announce(i18n::Tf(originallyHidden ? L"a11y.announce.stillHidden" : L"a11y.announce.shown",
                                          {item.displayName}));
        }
        else
        {
            ShowToast(i18n::Tf(L"toast.failed", {L"1"}), false, ToastSeverity::Error);
        }
    }

    window_.ModelChanged();
}

void App::HandleRestoreAll()
{
    StateLock stateGuard;  // serialise with the other process
    if (!stateGuard.held())
    {
        LogLine(L"state lock unavailable, leaving the state alone");
        return;
    }
    store_.Load();  // the file, not our memory, is the truth
    MergeRecords();  // and the list has to show what the file now says
    int restored = 0;
    std::vector<std::wstring> restoredKeys;
    std::vector<std::wstring> restoredPaths;
    for (auto& record : store_.Records())
    {
        bool originallyHidden = record.wasHidden;
        if (SetShortcutHidden(record.path, originallyHidden) == ApplyStatus::Ok)
        {
            NotifyShellItem(record.path);
            restoredKeys.push_back(record.key);
            restoredPaths.push_back(record.path);
            ++restored;
        }
    }
    // Only forget the ones that really came back: a failed restore must stay
    // fixable instead of leaving a hidden shortcut nobody manages.
    const std::vector<StoredRecord> beforeRecords = store_.Records();
    for (const auto& key : restoredKeys) store_.Erase(key);
    if (!store_.Save())
    {
        // The disk still says these are hidden, so undo the restore instead of
        // letting the watcher quietly put them back with no gesture from the user.
        bool undoFailed = false;
        for (const auto& path : restoredPaths)
        {
            if (SetShortcutHidden(path, true) != ApplyStatus::Ok) undoFailed = true;
            NotifyShellItem(path);
        }
        if (!undoFailed) store_.Records() = beforeRecords;
        else LogLine(L"restore: could not undo every change, keeping the records");
        last_.valid = false;
        MergeRecords();
        window_.ModelChanged();
        ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
        return;
    }
    last_.valid = false;
    MergeRecords();
    window_.ModelChanged();
    ShowToast(i18n::Tf(L"toast.unhidden", {std::to_wstring(restored)}), false, ToastSeverity::Success);
}

// The shared body: actions[i] = {item index, hide?}. A uniform hide/show batch and
// the mixed "invert" both come through here, so they are one transaction item for
// item, with one save, one toast and one undo step.
void App::HandleToggleActions(const std::vector<std::pair<int, bool>>& actions)
{
    StateLock stateGuard;  // serialise with the other process
    if (!stateGuard.held())
    {
        LogLine(L"state lock unavailable, leaving the state alone");
        return;
    }
    store_.Load();  // the file, not our memory, is the truth
    MergeRecords();  // and the list has to show what the file now says
    // A group change is one transaction: keep enough to undo all of it.
    const std::vector<StoredRecord> beforeRecords = store_.Records();
    struct GroupUndo { std::wstring path; bool wasHidden; };
    std::vector<GroupUndo> undo;

    int changed = 0;
    int changedHide = 0;
    int changedShow = 0;
    std::vector<std::wstring> touched;
    std::vector<char> applied;  // parallel to touched: 1 = hidden now, 0 = shown now

    {
        // Same rule as a single hide: every intent is recorded before any file is
        // touched, so a crash in the middle of a batch cannot orphan a shortcut
        // that this tool has no record of.
        bool recordedAny = false;
        for (const auto& action : actions)
        {
            const int index = action.first;
            const bool hide = action.second;
            if (index < 0 || index >= static_cast<int>(model_.items.size())) continue;
            if (!hide) continue;
            ShortcutItem& item = model_.items[index];
            if (hide == (item.managed && item.desiredHidden)) continue;
            if (store_.Find(item.key)) continue;
            StoredRecord& record = store_.Ensure(item.key, item.scope);
            record.path = item.path;
            DWORD attributes = 0;
            ReadAttributes(item.path, attributes);
            record.wasHidden = (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
            recordedAny = true;
        }
        if (recordedAny && !store_.Save())
        {
            store_.Records() = beforeRecords;
            MergeRecords();
            window_.ModelChanged();
            ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
            return;
        }
    }

    for (const auto& action : actions)
    {
        const int index = action.first;
        const bool hide = action.second;
        if (index < 0 || index >= static_cast<int>(model_.items.size())) continue;
        ShortcutItem& item = model_.items[index];
        if (hide == (item.managed && item.desiredHidden)) continue;
        if (hide)
        {
            // A record created by the pre-pass belongs to this batch, so a hide
            // that fails has to drop it again; one that existed before must stay.
            bool createdHere = true;
            for (const auto& previous : beforeRecords)
            {
                if (previous.key == item.key)
                {
                    createdHere = false;
                    break;
                }
            }
            StoredRecord* record = store_.Find(item.key);
            DWORD attributes = 0;
            ReadAttributes(item.path, attributes);
            if (!record)
            {
                record = &store_.Ensure(item.key, item.scope);
                record->path = item.path;
                record->wasHidden = (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
            }
            const ApplyStatus hideStatus = SetShortcutHidden(item.path, true);
            if (hideStatus == ApplyStatus::Ok)
            {
                record->desiredHidden = true;
                item.managed = true;
                item.desiredHidden = true;
                item.hiddenOnDisk = true;
                undo.push_back({item.path, (attributes & FILE_ATTRIBUTE_HIDDEN) != 0});
                NotifyShellItem(item.path);
                touched.push_back(item.key);
                applied.push_back(1);
                ++changed;
                ++changedHide;
            }
            else if (createdHere)
            {
                // The hide failed, so this record would describe something we
                // never touched; drop it instead of persisting a phantom.
                store_.Erase(item.key);
            }
        }
        else
        {
            StoredRecord* record = store_.Find(item.key);
            bool originallyHidden = record && record->wasHidden;
            DWORD beforeAttributes = 0;
            ReadAttributes(item.path, beforeAttributes);  // the state right before this change
            if (SetShortcutHidden(item.path, originallyHidden) == ApplyStatus::Ok)
            {
                store_.Erase(item.key);
                item.managed = false;
                item.desiredHidden = false;
                item.hiddenOnDisk = originallyHidden;
                undo.push_back({item.path, (beforeAttributes & FILE_ATTRIBUTE_HIDDEN) != 0});
                NotifyShellItem(item.path);
                touched.push_back(item.key);
                applied.push_back(0);
                ++changed;
                ++changedShow;
            }
        }
    }
    if (!store_.Save())
    {
        // Undo the attributes in reverse, then put the records back as they were:
        // a failed batch must not leave hidden shortcuts nobody manages.
        bool undoFailed = false;
        for (auto it = undo.rbegin(); it != undo.rend(); ++it)
        {
            if (SetShortcutHidden(it->path, it->wasHidden) != ApplyStatus::Ok) undoFailed = true;
            NotifyShellItem(it->path);
        }
        if (!undoFailed) store_.Records() = beforeRecords;
        else LogLine(L"group: some changes could not be undone, keeping the records");
        last_.valid = false;
        MergeRecords();
        window_.ModelChanged();
        ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
        return;
    }
    if (changed > 0)
    {
        last_.keys = touched;
        last_.states = applied;
        last_.valid = true;
    }
    else
    {
        last_.valid = false;
    }
    window_.ModelChanged();
    std::wstring toastText;
    if (changedHide > 0 && changedShow > 0)
        toastText = i18n::Tf(L"toast.inverted", {std::to_wstring(changedHide), std::to_wstring(changedShow)});
    else if (changedHide > 0)
        toastText = i18n::Tf(L"toast.hidden", {std::to_wstring(changedHide)});
    else if (changedShow > 0)
        toastText = i18n::Tf(L"toast.unhidden", {std::to_wstring(changedShow)});
    else
    {
        bool anyHide = false;
        for (const auto& action : actions) anyHide = anyHide || action.second;
        toastText = i18n::Tf(anyHide ? L"toast.hidden" : L"toast.unhidden", {std::wstring(L"0")});
    }
    ShowToast(toastText, changed > 0, changed > 0 ? ToastSeverity::Success : ToastSeverity::Info);
    // The same sentence the toast shows, spoken: a batch change otherwise has no
    // voice (single-row toggles already announce through HandleToggle).
    if (changed > 0 && window_.Handle()) window_.Announce(toastText);
}

void App::HandleToggleMany(const std::vector<int>& itemIndices, bool hide)
{
    std::vector<std::pair<int, bool>> actions;
    actions.reserve(itemIndices.size());
    for (int index : itemIndices) actions.emplace_back(index, hide);
    HandleToggleActions(actions);
}

void App::HandleInvertMany(const std::vector<int>& itemIndices)
{
    std::vector<std::pair<int, bool>> actions;
    actions.reserve(itemIndices.size());
    for (int index : itemIndices)
    {
        if (index < 0 || index >= static_cast<int>(model_.items.size())) continue;
        const ShortcutItem& item = model_.items[index];
        const bool hidden = item.managed && item.desiredHidden;
        actions.emplace_back(index, !hidden);  // hidden -> show, visible -> hide
    }
    HandleToggleActions(actions);
}

void App::HandleHideGroup(bool hide)
{
    // The group action is a bulk toggle over the first group on screen: uninstall
    // rows under 卸载类, the hidden ones under 已隐藏 (the two filters that have the
    // button). The multi-selection's Space/Enter batch goes through the same
    // HandleToggleMany.
    std::vector<int> indices;
    const bool hiddenGroup = model_.filter == FilterMode::Hidden;
    for (int index : model_.rows)
    {
        const ShortcutItem& item = model_.items[index];
        if (hiddenGroup ? (item.managed && item.desiredHidden) : item.isUninstall) indices.push_back(index);
    }
    HandleToggleMany(indices, hide);
}

void App::HandleAutostart(AutostartMode mode)
{
    // Re-selecting the mode that is already running must not restart the watcher:
    // that would blink the tray icon away just as the user reaches for it.
    if (mode == store_.Settings().autostart &&
        (mode == AutostartMode::Watch || mode == AutostartMode::Silent))
    {
        HANDLE running = OpenMutexW(SYNCHRONIZE, FALSE, BackgroundMutexName().c_str());
        if (running)
        {
            CloseHandle(running);
            window_.SetAutostartMode(mode);
            return;
        }
    }

    // A standard account that elevated with an administrator's credentials
    // cannot keep an elevated watcher of its own: a sign-in task for it runs
    // with a standard token. Say what the watch will cover, and only start it
    // if the user agrees.
    if (mode != AutostartMode::Off && EffectiveUser().borrowed)
    {
        const std::wstring message =
            i18n::Tf(L"dialog.standard_autostart", {EffectiveUser().userName});
        if (MessageBoxW(window_.Handle(), message.c_str(), i18n::T(L"app.title"),
                        MB_OKCANCEL | MB_ICONINFORMATION) != IDOK)
        {
            // Cancel: leave the mode as it was, no task and no setting change.
            window_.SetAutostartMode(store_.Settings().autostart);
            return;
        }
    }

    // Registering a task talks to the Task Scheduler service; doing that on the
    // UI thread can leave the window unresponsive if the service is busy. The
    // result comes back as WM_APP_AUTOSTART_DONE.
    HWND hwnd = window_.Handle();
    window_.SetAutostartMode(mode);

    std::thread([hwnd, mode]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool ok = (mode == AutostartMode::Off) ? RemoveAutostart() : InstallAutostart(mode);
        CoUninitialize();
        if (hwnd) PostMessageW(hwnd, WM_APP_AUTOSTART_DONE, ok ? 1u : 0u, static_cast<LPARAM>(mode));
    }).detach();
}

void App::HandleOpenLocation(int itemIndex)
{
    if (itemIndex < 0 || itemIndex >= static_cast<int>(model_.items.size())) return;
    std::wstring args = L"/select,\"" + model_.items[itemIndex].path + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

void App::HandleUndo()
{
    StateLock stateGuard;  // serialise with the other process
    if (!last_.valid || !stateGuard.held()) return;
    const LastAction action = last_;
    last_.valid = false;
    for (size_t k = 0; k < action.keys.size(); ++k)
    {
        const std::wstring& key = action.keys[k];
        const bool wasHidden = k < action.states.size() && action.states[k] != 0;
        for (int i = 0; i < static_cast<int>(model_.items.size()); ++i)
        {
            if (model_.items[i].key != key) continue;
            HandleToggle(i, !wasHidden, false);  // the undo's own toast must not offer another
            break;
        }
    }
    last_.valid = false;
}

void App::HandleRescan()
{
    StartScan();
}

void App::ShowToast(const std::wstring& text, bool undoable, ToastSeverity severity)
{
    if (window_.Handle()) window_.ShowToast(text, undoable, severity);
}

int App::ApplyDesired(bool notify, int* failed)
{
    int failedHere = 0;
    int changed = 0;
    const bool limited = LimitedWatch();
    for (auto& record : store_.Records())
    {
        if (!record.desiredHidden) continue;
        // A limited watcher has no rights over the all-users Start menu: skip
        // those records instead of trying and failing on every pass.
        if (limited && record.scope == ShortcutScope::Machine) continue;
        DWORD attributes = 0;
        if (!ReadAttributes(record.path, attributes))
        {
            LogLineF(L"  missing: %s", record.path.c_str());
            continue;
        }
        if ((attributes & FILE_ATTRIBUTE_HIDDEN) != 0) continue;
        const ApplyStatus status = SetShortcutHidden(record.path, true);
        if (status == ApplyStatus::Ok)
        {
            if (notify) NotifyShellItem(record.path);
            ++changed;
        }
        else
        {
            // A sign-in run that could not hide something must say so, or the
            // scheduler reports success for work that never happened.
            LogLineF(L"  could not hide (%d): %s", static_cast<int>(status), record.path.c_str());
            if (status == ApplyStatus::Failed) ++failedHere;
        }
    }
    // Deliberately not saved: a watcher that rewrites the file also rewrites
    // the settings it does not own, and can revert a mode change made meanwhile.
    if (failed) *failed = failedHere;
    return changed;
}

int App::RunGui(int showCommand)
{
    window_.callbacks.toggleItem = [this](int index, bool hidden) { HandleToggle(index, hidden); };
    window_.callbacks.toggleItems = [this](const std::vector<int>& indices, bool hidden) {
        HandleToggleMany(indices, hidden);
    };
    window_.callbacks.invertItems = [this](const std::vector<int>& indices) { HandleInvertMany(indices); };
    window_.callbacks.rescan = [this]() { HandleRescan(); };
    window_.callbacks.restoreAll = [this]() { HandleRestoreAll(); };
    window_.callbacks.hideUninstallGroup = [this](bool hide) { HandleHideGroup(hide); };
    window_.callbacks.autostartChanged = [this](AutostartMode mode) { HandleAutostart(mode); };
    window_.callbacks.languageChanged = [this](const std::wstring& code) {
        StateLock stateGuard;
        if (!stateGuard.held())
        {
            store_.Load();  // only a read, for the rollback below
            window_.SetLanguageQuiet(store_.Settings().language);
            window_.ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
            return;
        }
        store_.Load();  // a concurrent restore may have changed the file
        const std::wstring previous = store_.Settings().language;
        store_.Settings().language = code;
        if (store_.Save()) return;
        // The language changed in the session but will not survive a restart:
        // say so and put the interface back to what the file actually says.
        LogLine(L"language: could not be saved, restoring the stored one");
        window_.SetLanguageQuiet(previous);
        window_.ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
    };
    window_.callbacks.filterChanged = [this](FilterMode mode) {
        StateLock stateGuard;
        if (!stateGuard.held())
        {
            store_.Load();  // only a read, for the rollback below
            model_.filter = store_.Settings().filter;
            window_.RebuildDisplay();
            window_.ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
            return;
        }
        store_.Load();  // a concurrent save may have changed the file
        const FilterMode previous = store_.Settings().filter;
        store_.Settings().filter = mode;
        if (store_.Save()) return;
        // Applied for this session but not saved: say so and put the list back.
        LogLine(L"filter: could not be saved, restoring the stored one");
        model_.filter = previous;
        window_.RebuildDisplay();
        window_.ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
    };
    window_.callbacks.undo = [this]() { HandleUndo(); };
    window_.callbacks.openLocation = [this](int index) { HandleOpenLocation(index); };
    window_.callbacks.scanDone = [this]() { FinishScan(); };
    window_.callbacks.autostartDone = [this](bool ok, AutostartMode mode) {
        if (!ok)
        {
            LogLineF(L"Autostart change failed: %s", AutostartLastError().c_str());
            window_.SetAutostartMode(store_.Settings().autostart);
            window_.ShowToast(i18n::T(L"error.task"), false, ToastSeverity::Error);
            return;
        }
        {
            StateLock stateGuard;
            if (!stateGuard.held())
            {
                // The task may have changed, but the setting was not recorded, so
                // do not publish a mode that will not survive the next launch.
                window_.SetAutostartMode(store_.Settings().autostart);
                window_.ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
                return;
            }
            store_.Load();
            store_.Settings().autostart = mode;
            if (!store_.Save())
            {
                LogLine(L"autostart: could not be saved, keeping the stored mode");
                store_.Load();  // back to what the file actually says
                window_.SetAutostartMode(store_.Settings().autostart);
                window_.ShowToast(i18n::T(L"error.store"), false, ToastSeverity::Error);
                // Put the sign-in task back in line with the stored mode, or the
                // next launch would install a task for a setting that was never saved.
                const AutostartMode stored = store_.Settings().autostart;
                std::thread([stored]() {
                    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                    if (stored == AutostartMode::Off) RemoveAutostart();
                    else InstallAutostart(stored);
                    CoUninitialize();
                }).detach();
                return;
            }
        }
        window_.SetAutostartMode(mode);
        // Tell the watcher what it should be. It adjusts its own icon and exits
        // when the mode stops wanting one, so nothing is restarted here and the
        // icon never blinks. A watcher is started only when none is running.
        bool launched = true;
        session::Publish(static_cast<int>(mode));
        if (mode == AutostartMode::Watch || mode == AutostartMode::Silent)
        {
            bool alreadyRunning = false;
            if (HANDLE slot = OpenMutexW(SYNCHRONIZE, FALSE, BackgroundMutexName().c_str()))
            {
                alreadyRunning = true;
                CloseHandle(slot);
            }
            if (!alreadyRunning)
            {
                const wchar_t* watcherArguments = LogEnabled() ? L"--background --log" : L"--background";
                const INT_PTR started = reinterpret_cast<INT_PTR>(
                    ShellExecuteW(nullptr, L"open", GetExePath().c_str(), watcherArguments, nullptr, SW_SHOWNORMAL));
                if (started <= 32)
                {
                    launched = false;
                    LogLineF(L"mode: watcher launch failed: %lld", static_cast<long long>(started));
                    window_.ShowToast(i18n::T(L"error.watcher"), false, ToastSeverity::Error);
                }
            }
        }
        if (launched && (mode == AutostartMode::Watch || mode == AutostartMode::Silent))
            window_.ShowToast(i18n::T(L"toast.watchOn"), false);
        if (mode == AutostartMode::Once) window_.ShowToast(i18n::T(L"toast.onceOn"), false);
        if (mode == AutostartMode::Off) window_.ShowToast(i18n::T(L"error.task_removed"), false);
    };

    if (!window_.Create(instance_, showCommand)) return 1;
    if (previewFocus_ >= 0) window_.SetPreviewFocus(previewFocus_);

    model_.loading = true;
    StartScan();

    // Reconcile the sign-in task with the stored mode in both directions: a task
    // that Windows update or a cleanup tool removed comes back, and a task left
    // behind by an earlier mode is removed instead of firing at every sign-in.
    const AutostartMode savedMode = store_.Settings().autostart;
    if (!SkipStartupTaskReconcile())
    {
        std::thread([savedMode]() {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            if (savedMode == AutostartMode::Off)
            {
                if (IsAutostartInstalled())
                {
                    LogLine(L"startup: removing a task the stored mode no longer wants");
                    RemoveAutostart();
                }
            }
            else
            {
                // A task that merely exists is not enough: it can point at an old copy
                // or carry the arguments of a previous mode. Compare and rewrite when
                // it does not describe this executable and this mode.
                const wchar_t* expectedArgs = (savedMode == AutostartMode::Once) ? L"--apply" : L"--background";
                const std::wstring exePath = GetExePath();
                std::wstring taskPath;
                std::wstring taskArgs;
                const bool installed = IsAutostartInstalled();
                const bool readable = installed && ReadAutostartAction(taskPath, taskArgs);
                const bool matches = readable && EqualsI(taskPath, exePath) && EqualsI(taskArgs, expectedArgs);
                if (!matches)
                {
                    LogLineF(L"startup: task does not match (installed=%d readable=%d path=%s args=%s), rewriting",
                             installed ? 1 : 0, readable ? 1 : 0, taskPath.c_str(), taskArgs.c_str());
                    InstallAutostart(savedMode);
                }
            }
            CoUninitialize();
        }).detach();
    }

    // Bring the runtime in line with the saved mode: publish it so a running
    // watcher adjusts, and start one when the mode wants it but none is running.
    session::Publish(static_cast<int>(savedMode));
    if (savedMode == AutostartMode::Watch || savedMode == AutostartMode::Silent)
    {
        bool alreadyRunning = false;
        if (HANDLE slot = OpenMutexW(SYNCHRONIZE, FALSE, BackgroundMutexName().c_str()))
        {
            alreadyRunning = true;
            CloseHandle(slot);
        }
        if (!alreadyRunning)
        {
            const wchar_t* watcherArguments = LogEnabled() ? L"--background --log" : L"--background";
            const INT_PTR started = reinterpret_cast<INT_PTR>(
                ShellExecuteW(nullptr, L"open", GetExePath().c_str(), watcherArguments, nullptr, SW_SHOWNORMAL));
            if (started <= 32)
            {
                LogLineF(L"watcher launch failed: %lld", static_cast<long long>(started));
                window_.ShowToast(i18n::T(L"error.watcher"), false, ToastSeverity::Error);
            }
            else
            {
                LogLineF(L"startup: launched watcher %lld", static_cast<long long>(started));
            }
        }
        else
        {
            LogLine(L"startup: a watcher is already running");
        }
    }

    if (!capturePath_.empty())
    {
        HWND hwnd = window_.Handle();
        SetForegroundWindow(hwnd);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        DWORD start = GetTickCount();
        while (GetTickCount() - start < 1200)
        {
            MSG pending{};
            while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&pending);
                DispatchMessageW(&pending);
            }
            Sleep(10);
        }
        CaptureWindowToPng(hwnd, capturePath_);
        // WM_DESTROY stops the icon pool and posts WM_QUIT. Posting WM_QUIT
        // directly here skipped that teardown, leaving joinable icon threads
        // for the destructor to terminate on.
        DestroyWindow(hwnd);
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}

int App::RunSilentApply()
{
    StateLock stateGuard;  // serialise with the other process
    if (!stateGuard.held())
    {
        LogLine(L"state lock unavailable, leaving the state alone");
        return 1;
    }
    int failed = 0;
    const bool loaded = store_.Load();
    MergeRecords();  // and the list has to show what the file now says
    LogLineF(L"Silent apply: user=%s sid=%s borrowed=%d limited=%d", EffectiveUser().account.c_str(),
             EffectiveUser().sid.c_str(), EffectiveUser().borrowed ? 1 : 0, LimitedWatch() ? 1 : 0);
    int changed = ApplyDesired(true, &failed);
    LogLineF(L"Silent apply finished, %d re-hidden, %d failed, state readable=%d", changed, failed, loaded ? 1 : 0);
    return (loaded && failed == 0) ? 0 : 1;
}

int App::RunRestoreAll()
{
    StateLock stateGuard;  // serialise with the other process
    if (!stateGuard.held())
    {
        LogLine(L"state lock unavailable, leaving the state alone");
        return 1;
    }
    store_.Load();  // the file, not our memory, is the truth
    MergeRecords();  // and the list has to show what the file now says
    int restored = 0;
    std::vector<std::wstring> restoredKeys;
    std::vector<std::wstring> restoredPaths;
    int restoreFailed = 0;
    for (auto& record : store_.Records())
    {
        bool originallyHidden = record.wasHidden;
        const ApplyStatus restoreStatus = SetShortcutHidden(record.path, originallyHidden);
        if (restoreStatus == ApplyStatus::Ok)
        {
            NotifyShellItem(record.path);
            restoredKeys.push_back(record.key);
            restoredPaths.push_back(record.path);
            ++restored;
        }
        else if (restoreStatus == ApplyStatus::Missing)
        {
            // The shortcut file is gone: nothing to restore, and a record for a
            // path that does not exist is only a stale entry. Forget it.
            restoredKeys.push_back(record.key);
            LogLineF(L"  the shortcut no longer exists, dropping its record: %s", record.path.c_str());
        }
        else if (restoreStatus == ApplyStatus::Failed)
        {
            ++restoreFailed;
            LogLineF(L"  could not restore: %s", record.path.c_str());
        }
    }
    // Only forget the ones that really came back: a failed restore must stay
    // fixable instead of leaving a hidden shortcut nobody manages.
    const std::vector<StoredRecord> beforeRecords = store_.Records();
    for (const auto& key : restoredKeys) store_.Erase(key);
    if (!store_.Save())
    {
        // The file still says these are hidden, so undo the restore: otherwise
        // the next apply hides them again with no gesture from the user.
        for (const auto& path : restoredPaths)
        {
            SetShortcutHidden(path, true);
            NotifyShellItem(path);
        }
        store_.Records() = beforeRecords;
        LogLine(L"Restore all could not be recorded, undoing it");
        return 1;
    }
    // Uninstall / Reset is machine-wide: the other accounts' user records live in
    // their own profiles' AppData. Restore every one of those too.
    int otherRestored = 0;
    int otherFailed = 0;
    if (!UsesSelfContainedData() || HasTestOtherProfiles())  // portable / NOUI_DATA_DIR: this account only
    for (const std::wstring& file : OtherUserRecordFiles())
    {
        std::vector<StoredRecord> records;
        if (!ReadRecordsFile(file, ShortcutScope::User, records))
        {
            LogLineF(L"  cannot read another user's records: %s", file.c_str());
            ++otherFailed;
            continue;
        }
        std::vector<StoredRecord> remaining;
        std::vector<std::wstring> restoredHere;
        for (const StoredRecord& record : records)
        {
            const ApplyStatus status = SetShortcutHidden(record.path, record.wasHidden);
            if (status == ApplyStatus::Ok)
            {
                NotifyShellItem(record.path);
                restoredHere.push_back(record.path);
                ++otherRestored;
            }
            else if (status == ApplyStatus::Missing)
            {
                // File gone: drop the record (it is not added to remaining).
                LogLineF(L"  shortcut no longer exists (other user), dropping its record: %s",
                         record.path.c_str());
            }
            else
            {
                remaining.push_back(record);
                ++otherFailed;
                LogLineF(L"  could not restore (other user): %s", record.path.c_str());
            }
        }
        if (!WriteRecordsFile(file, remaining))
        {
            // The file still lists them: put the hidden bit back the way the record
            // says, instead of leaving a visible shortcut the next apply re-hides.
            for (const std::wstring& path : restoredHere)
            {
                SetShortcutHidden(path, true);
                NotifyShellItem(path);
            }
            LogLineF(L"  could not record the other user's restore: %s", file.c_str());
            ++otherFailed;
        }
    }
    if (otherRestored > 0)
        LogLineF(L"Restore all also restored %d shortcut(s) of other users", otherRestored);

    LogLineF(L"Restore all finished, %d shortcut(s) restored", restored);
    if (restoreFailed > 0 || otherFailed > 0)
    {
        LogLineF(L"%d shortcut(s) could not be restored", restoreFailed + otherFailed);
        return 1;
    }
    return 0;
}

int App::RunSelfTest()
{
    std::wstring report;
    ScanBlocking();
    report += Fmt(L"scanned=%d\r\n", static_cast<int>(model_.items.size()));
    if (model_.items.empty())
    {
        report += L"FAIL: nothing scanned\r\n";
        EnsureDirectory(GetDataDir());
        WriteWholeFileAtomic(JoinPath(GetDataDir(), L"selftest.txt"), Narrow(report));
        return 1;
    }

    int index = 0;
    for (int i = 0; i < static_cast<int>(model_.items.size()); ++i)
    {
        if (model_.items[i].isUninstall) { index = i; break; }
    }
    const std::wstring path = model_.items[index].path;
    const std::wstring key = model_.items[index].key;
    report += Fmt(L"target=%s\r\n", path.c_str());

    DWORD before = 0;
    ReadAttributes(path, before);

    HandleToggle(index, true);
    DWORD afterHide = 0;
    ReadAttributes(path, afterHide);
    report += Fmt(L"hide   : bit=%d managed=%d record=%d\r\n", (afterHide & FILE_ATTRIBUTE_HIDDEN) ? 1 : 0,
                  model_.items[index].managed ? 1 : 0, store_.Find(key) ? 1 : 0);

    HandleToggle(index, false);
    DWORD afterShow = 0;
    ReadAttributes(path, afterShow);
    report += Fmt(L"unhide : bit=%d managed=%d record=%d\r\n", (afterShow & FILE_ATTRIBUTE_HIDDEN) ? 1 : 0,
                  model_.items[index].managed ? 1 : 0, store_.Find(key) ? 1 : 0);

    // The hide has to take effect and be recorded, and the unhide has to put
    // back exactly the bit that was there before.
    bool ok = (afterHide & FILE_ATTRIBUTE_HIDDEN) != 0;
    ok = ok && (before & FILE_ATTRIBUTE_HIDDEN) == (afterShow & FILE_ATTRIBUTE_HIDDEN);

    // Case 2: a shortcut that was already hidden before this tool touched it
    // must stay hidden when the user unchecks it again.
    int second = -1;
    for (int i = 0; i < static_cast<int>(model_.items.size()); ++i)
    {
        if (i != index) { second = i; break; }
    }
    if (second >= 0)
    {
        const std::wstring path2 = model_.items[second].path;
        SetFileAttributesW(path2.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_ARCHIVE);
        HandleToggle(second, true);
        HandleToggle(second, false);
        DWORD afterSecond = 0;
        ReadAttributes(path2, afterSecond);
        bool hiddenKept = (afterSecond & FILE_ATTRIBUTE_HIDDEN) != 0;
        report += Fmt(L"external: bit=%d managed=%d\r\n", hiddenKept ? 1 : 0,
                      model_.items[second].managed ? 1 : 0);
        ok = ok && hiddenKept && !model_.items[second].managed;
        SetFileAttributesW(path2.c_str(), FILE_ATTRIBUTE_ARCHIVE);
    }

    report += ok ? L"RESULT: ok\r\n" : L"RESULT: mismatch\r\n";
    EnsureDirectory(GetDataDir());
    WriteWholeFileAtomic(JoinPath(GetDataDir(), L"selftest.txt"), Narrow(report));
    LogLine(L"Self test finished");
    return ok ? 0 : 1;
}

int App::RunCleanup()
{
    // An open window holds its own idea of what is managed. If it touched a
    // shortcut after the restore below, the uninstaller would delete the program
    // and leave that shortcut hidden with nobody to release it, so close it the
    // same way the tray's Quit does, and wait for it to go.
    bool windowGone = true;
    if (HWND window = FindWindowW(L"NoUninstallIcon.MainWindow", nullptr))
    {
        LogLine(L"cleanup: closing the open window first");
        const bool posted = PostMessageW(window, WM_CLOSE, 0, 0) != 0;
        if (!posted)
        {
            // Typically a window at a higher integrity level, which cannot be
            // told to close from here. Waiting for it would be dead time.
            LogLineF(L"cleanup: cannot close the window (err=%lu)", GetLastError());
        }
        for (int tick = 0; posted && tick < 40 && IsWindow(window); ++tick) Sleep(50);
        windowGone = !IsWindow(window);
        if (!windowGone) LogLine(L"cleanup: the window is still open");
    }

    // Uninstalling must leave nothing running: tell the watcher the mode is off
    // and wait for it to go, so it cannot re-hide shortcuts during the restore.
    // Persist Off as well: cleanup runs before the uninstaller deletes the
    // executable, and a stored Watch would recreate the task on a later launch.
    // A failure here is reported at the end, never as an early exit: the restore
    // still has to happen even when the mode could not be written down.
    bool offSaved = false;
    {
        StateLock stateGuard;  // released before waiting for the watcher
        if (!stateGuard.held())
        {
            LogLine(L"cleanup: state lock unavailable, skipping the off marker");
        }
        else
        {
            store_.Load();
            store_.Settings().autostart = AutostartMode::Off;
            offSaved = store_.Save();
            if (!offSaved) LogLine(L"cleanup: the off mode could not be recorded");
        }
    }

    session::Publish(static_cast<int>(AutostartMode::Off));
    bool watcherGone = false;
    for (int tick = 0; tick < kWatcherStopWaitTicks && !watcherGone; ++tick)
    {
        HANDLE slot = OpenMutexW(SYNCHRONIZE, FALSE, BackgroundMutexName().c_str());
        if (!slot)
        {
            watcherGone = true;
        }
        else
        {
            CloseHandle(slot);
            Sleep(100);
        }
    }
    if (!watcherGone)
    {
        HANDLE slot = OpenMutexW(SYNCHRONIZE, FALSE, BackgroundMutexName().c_str());
        if (!slot)
            watcherGone = true;
        else
            CloseHandle(slot);
    }
    if (!watcherGone)
    {
        // Do not go on to delete the state while a watcher could still re-hide a
        // shortcut from the records in its memory.
        LogLine(L"cleanup: the watcher is still running; leaving tasks, data and shortcuts alone");
        return 1;
    }

    const bool selfContained = UsesSelfContainedData();
    if (!selfContained)
    {
        // Installed cleanup is machine-wide; a copy in another signed-in session
        // cannot see the session-local Off publish or the background mutex. Stop
        // it now so it cannot keep the exe mapped or write its state back.
        int terminated = 0;
        int remaining = 0;
        if (!TerminateOtherInstances(terminated, remaining))
        {
            LogLineF(L"cleanup: could not stop %d other running instance(s); leaving tasks, data and shortcuts alone",
                     remaining);
            return 1;
        }
        if (terminated > 0) LogLineF(L"cleanup: stopped %d other running instance(s)", terminated);
    }
    // An installed copy is machine-wide and clears every account's task; a
    // portable copy only ever made a task for this account.
    const bool taskRemoved = selfContained ? RemoveAutostart() : RemoveAllAutostartTasks();
    if (!taskRemoved) LogLine(L"cleanup: could not remove the task");
    const int restore = RunRestoreAll();
    bool dataRemoved = false;
    if (restore == 0)
    {
        // Everything is restored, so the data itself can go too — for every
        // account in the installed case: this user's directory, the machine
        // (ProgramData) directory and each other profile's AppData. A portable
        // copy (or the test override) stays within its own data directory.
        std::vector<std::wstring> dirs;
        dirs.push_back(GetDataDir());
        dirs.push_back(GetMachineDataDir());
        if (!selfContained || HasTestOtherProfiles())
            for (const std::wstring& dir : OtherUserDataDirs()) dirs.push_back(dir);
        std::sort(dirs.begin(), dirs.end());
        dirs.erase(std::unique(dirs.begin(), dirs.end()), dirs.end());
        dataRemoved = true;
        for (const std::wstring& dir : dirs)
        {
            if (RemoveDirectoryTree(dir))
                LogLineF(L"cleanup: removed data directory %s", dir.c_str());
            else
            {
                dataRemoved = false;
                LogLineF(L"cleanup: could not remove data directory %s", dir.c_str());
            }
        }
    }
    // A window that could not be closed still holds a model that could re-hide
    // a shortcut after this restore, so the caller must not be told it is clean.
    return (offSaved && taskRemoved && restore == 0 && windowGone && dataRemoved) ? 0 : 1;
}

int App::RunWatch(bool showTray)
{
    // Only one watcher may run; the sign-in task normally owns it.
    SetLastError(0);
    HANDLE slot = CreateMutexW(nullptr, FALSE, BackgroundMutexName().c_str());
    const DWORD slotError = GetLastError();
    if (!slot || slotError == ERROR_ALREADY_EXISTS)
    {
        // NULL means we could not tell (access denied between integrity levels),
        // and starting a second watcher is worse than not starting one.
        if (slot) CloseHandle(slot);
        LogLineF(L"watcher: not starting (err=%lu)", slotError);
        return 0;
    }
    // Read the mode once, before the worker threads start touching the store.
    const bool initialTray = showTray && store_.Settings().autostart == AutostartMode::Watch;
    // Only the session the user is actually looking at works. The others idle.
    std::atomic<bool> sessionActive{SessionIsActive()};
    LogLineF(L"watcher: session active=%d", sessionActive.load() ? 1 : 0);
    LogLineF(L"watcher: user=%s sid=%s borrowed=%d limited=%d", EffectiveUser().account.c_str(),
             EffectiveUser().sid.c_str(), EffectiveUser().borrowed ? 1 : 0, LimitedWatch() ? 1 : 0);

    {
        StateLock stateGuard;  // the first apply must not overlap a restore
        if (!stateGuard.held())
        {
            LogLine(L"watcher: state lock busy, skipping the first apply");
        }
        else
        {
            store_.Load();  // a restore may have finished while we were starting
            const AutostartMode startMode = store_.Settings().autostart;
            if (startMode != AutostartMode::Watch && startMode != AutostartMode::Silent)
            {
                LogLineF(L"watcher: mode %d does not want a watcher, exiting", static_cast<int>(startMode));
                return 0;
            }
            if (sessionActive.load())
                ApplyDesired(true);
            else
                LogLine(L"watcher: session not active, skipping the first apply");
        }
    }

    std::stop_source stop;
    std::mutex applyMutex;

    // Resolved here, on a thread with COM initialised: the worker threads have
    // none, and SHGetKnownFolderPath fails there, which would silently leave the
    // watcher doing nothing at all.
    auto resolveRoot = [](const KNOWNFOLDERID& folder) -> std::wstring {
        wchar_t overridePath[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"NOUI_SCAN_ROOT", overridePath, MAX_PATH) > 0) return overridePath;
        if (IsEqualGUID(folder, FOLDERID_Programs)) return EffectiveUserStartMenuRoot();
        PWSTR path = nullptr;
        if (FAILED(SHGetKnownFolderPath(folder, KF_FLAG_DEFAULT, nullptr, &path)) || !path) return std::wstring();
        std::wstring root = path;
        CoTaskMemFree(path);
        return root;
    };

    const std::wstring userRoot = resolveRoot(FOLDERID_Programs);
    const std::wstring machineRoot = resolveRoot(FOLDERID_CommonPrograms);

    auto watcher = [&](std::wstring root)
    {
        if (root.empty())
        {
            LogLine(L"watcher: no folder to watch");
            return;
        }

        HANDLE notification = FindFirstChangeNotificationW(
            root.c_str(), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES |
                FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
        if (notification == INVALID_HANDLE_VALUE)
        {
            LogLineF(L"watcher: cannot watch %s err=%lu", root.c_str(), GetLastError());
            return;
        }

        while (!stop.stop_requested())
        {
            if (WaitForSingleObject(notification, 400) != WAIT_OBJECT_0) continue;
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            // A change while the session is not active is dropped on purpose: the
            // catch-up apply when it becomes active again covers everything.
            if (sessionActive.load())
            {
                std::lock_guard<std::mutex> guard(applyMutex);
                StateLock stateGuard;  // do not apply while a restore is running
                if (!stateGuard.held())
                {
                    LogLine(L"watcher: state lock busy, skipping this change");
                }
                else
                {
                    store_.Load();
                    ApplyDesired(true);
                }
            }
            if (!FindNextChangeNotification(notification)) break;
        }
        FindCloseChangeNotification(notification);
    };


    std::thread userWatcher(watcher, userRoot);
    // Only a watcher that may actually touch all-users shortcuts watches the
    // common Start menu.
    std::thread machineWatcher;
    if (!LimitedWatch()) machineWatcher = std::thread(watcher, machineRoot);


    // The tray window is always created; whether an icon is shown follows the
    // mode, so switching flavours never needs a restart.
    {
        tray::Callbacks callbacks;
        callbacks.openWindow = []() {
            // Bring the existing window forward instead of starting a second one.
            const HWND existing = FindWindowW(L"NoUninstallIcon.MainWindow", nullptr);
            if (existing)
            {
                if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
                // A background process is usually not allowed to steal the
                // foreground, so attach to the window thread for the call.
                const DWORD targetThread = GetWindowThreadProcessId(existing, nullptr);
                const DWORD thisThread = GetCurrentThreadId();
                if (targetThread && targetThread != thisThread)
                    AttachThreadInput(thisThread, targetThread, TRUE);
                SetForegroundWindow(existing);
                BringWindowToTop(existing);
                if (targetThread && targetThread != thisThread)
                    AttachThreadInput(thisThread, targetThread, FALSE);
                return;
            }
            ShellExecuteW(nullptr, L"open", GetExePath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        };
        callbacks.quit = []() {
            // Close the window first and wait for it to go: otherwise its own
            // reconciliation would notice a missing watcher and start a new one
            // just as this process exits.
            if (HWND existing = FindWindowW(L"NoUninstallIcon.MainWindow", nullptr))
            {
                PostMessageW(existing, WM_CLOSE, 0, 0);
                for (int tick = 0; tick < 40 && IsWindow(existing); ++tick)
                    Sleep(50);
            }
            PostQuitMessage(0);
        };
        tray::Start(instance_, i18n::T(L"app.title"), initialTray, callbacks);
    }

    // The watcher adjusts itself when the mode is published: no restart, so the
    // tray icon never blinks and no window is left without a watcher.
    HANDLE changeEvent = session::ChangeEvent();
    if (!changeEvent) LogLine(L"watcher: no change event; mode changes will not arrive");
    MSG message{};
    bool running = true;
    while (running)
    {
        const DWORD handleCount = changeEvent ? 1 : 0;
        // Wake at least once a second to notice lock / unlock / a session switch.
        const DWORD wait = MsgWaitForMultipleObjects(handleCount, &changeEvent, FALSE, 1000, QS_ALLINPUT);
        if (wait == WAIT_FAILED)
        {
            LogLineF(L"watcher: wait failed err=%lu", GetLastError());
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        const bool activeNow = SessionIsActive();
        if (activeNow != sessionActive.exchange(activeNow))
        {
            LogLineF(L"watcher: session active=%d", activeNow ? 1 : 0);
            if (activeNow)
            {
                // Coming back: re-read the one record set and catch up once. The
                // file events dropped while inactive need no replay — ApplyDesired
                // simply walks the current desired state.
                std::lock_guard<std::mutex> guard(applyMutex);
                StateLock stateGuard;
                if (!stateGuard.held())
                {
                    LogLine(L"watcher: state lock busy, skipping the catch-up apply");
                }
                else
                {
                    store_.Load();
                    const int caughtUp = ApplyDesired(true);
                    LogLineF(L"watcher: caught up after becoming active (%d changed)", caughtUp);
                }
            }
        }
        if (changeEvent && wait == WAIT_OBJECT_0)
        {
            ResetEvent(changeEvent);  // before reading: a publish now re-sets it
            const int mode = session::Mode();
            const bool wantsTray = mode == static_cast<int>(AutostartMode::Watch);
            const bool wantsWatching = wantsTray || mode == static_cast<int>(AutostartMode::Silent);
            LogLineF(L"watcher: mode=%d tray=%d keep=%d", mode, wantsTray ? 1 : 0, wantsWatching ? 1 : 0);
            if (showTray) tray::SetVisible(wantsTray);
            if (!wantsWatching) running = false;
            continue;
        }

        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                running = false;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    tray::Stop();
    stop.request_stop();
    if (userWatcher.joinable()) userWatcher.join();
    if (machineWatcher.joinable()) machineWatcher.join();
    return 0;
}

void App::ScanBlocking()
{
    auto outcome = std::make_unique<ScanOutcome>();
    ScanStartMenu(*outcome);
    model_.items = std::move(outcome->items);
    model_.loading = false;
    MergeRecords();
    window_.ModelChanged();
}

bool App::RenderScreenshot(const std::wstring& path, bool dark)
{
    const float width = 1040.0f;
    const float height = 760.0f;
    if (!window_.InitOffscreen()) return false;

    ComPtr<ID2D1Factory> factory;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf()))) return false;

    Theme theme = MakeTheme(dark);
    return RenderToPng(factory.Get(), path, static_cast<UINT>(width), static_cast<UINT>(height), theme.windowBg,
                       [&](ID2D1RenderTarget* target) { window_.RenderTo(target, width, height, dark); });
}

bool App::WriteDump(const std::wstring& path)
{
    ScanOutcome outcome;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ScanStartMenu(outcome);
    CoUninitialize();

    std::wstring text = L"No Uninstall Icon scan dump\r\n";
    text += Fmt(L"total=%d skipped=%d\r\n", static_cast<int>(outcome.items.size()), outcome.skipped);
    for (const auto& item : outcome.items)
    {
        text += (item.isUninstall ? L"[U] " : L"[ ] ");
        text += item.displayName;
        text += L"\t| sort=";
        text += item.sortName;
        text += L"\t| ";
        text += item.target;
        text += L"\t| hidden=";
        text += item.hiddenOnDisk ? L"1" : L"0";
        text += L"\r\n";
    }

    // Second section: the order actually shown in the window.
    Model model;
    model.items = std::move(outcome.items);
    model.loading = false;
    model.Recompute();
    text += L"\r\n=== display order ===\r\n";
    for (int row = 0; row < model.RowCount(); ++row)
    {
        const ShortcutItem* item = model.At(row);
        text += Fmt(L"%3d %s %s  (sort=%s)\r\n", row, item->isUninstall ? L"U" : L"-", item->displayName.c_str(),
                    item->sortName.c_str());
    }
    // The parent may be the data directory, which logging used to create.
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 0) EnsureDirectory(path.substr(0, slash));
    return WriteWholeFileAtomic(path, Narrow(text));
}

namespace {

bool WatcherRunning()
{
    HANDLE slot = OpenMutexW(SYNCHRONIZE, FALSE, BackgroundMutexName().c_str());
    if (!slot) return false;
    CloseHandle(slot);
    return true;
}

}  // namespace

int App::RunStopWatcher()
{
    // A lossless stop. The request travels through the shared section that a mode
    // change already uses, so nothing is written to state.dat: the stored mode is
    // whatever it was, and the next launch or sign-in starts a watcher again.
    if (!session::Init()) return 1;
    if (!WatcherRunning()) return 0;  // nothing to stop, and that is success

    LogLine(L"stop: asking the watcher to leave");
    session::Publish(session::kModeStopRequest);

    // The watcher removes its tray icon and joins its worker threads before it
    // exits, so the mutex disappearing is the signal that it really finished
    // rather than merely stopped looking.
    for (int tick = 0; tick < kWatcherStopWaitTicks; ++tick)
    {
        if (!WatcherRunning()) return 0;
        Sleep(100);
    }

    LogLine(L"stop: the watcher was still running after 10 seconds");
    return 1;
}

int App::RunStopInstances()
{
    int terminated = 0;
    int remaining = 0;
    const bool stopped = TerminateOtherInstances(terminated, remaining);
    LogLineF(L"stop instances: stopped=%d remaining=%d", terminated, remaining);
    return stopped ? 0 : 1;
}
