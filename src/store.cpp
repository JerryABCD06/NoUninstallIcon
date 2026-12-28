#include "store.h"

#include "scanner.h"
#include "util.h"

#include <algorithm>
#include <cstdlib>
#include <cwchar>

namespace {

constexpr int kSchemaVersion = 1;

// ---------------------------------------------------------------------------
// A small JSON reader. It only has to read the files this program writes (and
// tolerate fields a later version added), so it is a DOM over the usual JSON
// values. Unknown members are simply kept and ignored.
struct JsonValue
{
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    std::wstring text;  // the string value, or a number as written
    std::vector<JsonValue> array;
    std::vector<std::pair<std::wstring, JsonValue>> object;

    const JsonValue* Find(const wchar_t* name) const
    {
        for (const auto& member : object)
            if (member.first == name) return &member.second;
        return nullptr;
    }
};

class JsonReader
{
public:
    explicit JsonReader(const std::wstring& text) : text_(text) {}

    bool Parse(JsonValue& out)
    {
        SkipSpace();
        if (!Value(out)) return false;
        SkipSpace();
        return pos_ == text_.size();
    }

private:
    const std::wstring& text_;
    size_t pos_ = 0;
    int depth_ = 0;

    void SkipSpace()
    {
        while (pos_ < text_.size() &&
               (text_[pos_] == L' ' || text_[pos_] == L'\t' || text_[pos_] == L'\n' || text_[pos_] == L'\r'))
            ++pos_;
    }

    bool Literal(const wchar_t* word)
    {
        const size_t length = wcslen(word);
        if (text_.compare(pos_, length, word) != 0) return false;
        pos_ += length;
        return true;
    }

    bool Hex4(unsigned& out)
    {
        if (pos_ + 4 > text_.size()) return false;
        unsigned value = 0;
        for (int i = 0; i < 4; ++i)
        {
            const wchar_t c = text_[pos_++];
            unsigned digit = 0;
            if (c >= L'0' && c <= L'9') digit = static_cast<unsigned>(c - L'0');
            else if (c >= L'a' && c <= L'f') digit = static_cast<unsigned>(c - L'a' + 10);
            else if (c >= L'A' && c <= L'F') digit = static_cast<unsigned>(c - L'A' + 10);
            else return false;
            value = value * 16 + digit;
        }
        out = value;
        return true;
    }

    bool String(std::wstring& out)
    {
        if (pos_ >= text_.size() || text_[pos_] != L'"') return false;
        ++pos_;
        out.clear();
        while (pos_ < text_.size())
        {
            const wchar_t c = text_[pos_++];
            if (c == L'"') return true;
            if (c != L'\\')
            {
                if (c < 0x20) return false;
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size()) return false;
            const wchar_t escape = text_[pos_++];
            switch (escape)
            {
            case L'"': out.push_back(L'"'); break;
            case L'\\': out.push_back(L'\\'); break;
            case L'/': out.push_back(L'/'); break;
            case L'b': out.push_back(L'\b'); break;
            case L'f': out.push_back(L'\f'); break;
            case L'n': out.push_back(L'\n'); break;
            case L'r': out.push_back(L'\r'); break;
            case L't': out.push_back(L'\t'); break;
            case L'u':
            {
                unsigned code = 0;
                if (!Hex4(code)) return false;
                if (code >= 0xD800 && code <= 0xDBFF)
                {
                    if (pos_ + 2 > text_.size() || text_[pos_] != L'\\' || text_[pos_ + 1] != L'u') return false;
                    pos_ += 2;
                    unsigned low = 0;
                    if (!Hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                    const unsigned combined = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    out.push_back(static_cast<wchar_t>(0xD800 + ((combined - 0x10000) >> 10)));
                    out.push_back(static_cast<wchar_t>(0xDC00 + ((combined - 0x10000) & 0x3FF)));
                }
                else
                {
                    out.push_back(static_cast<wchar_t>(code));
                }
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool Value(JsonValue& out)
    {
        if (pos_ >= text_.size() || depth_ > 32) return false;
        const wchar_t c = text_[pos_];
        if (c == L'{')
        {
            ++pos_;
            ++depth_;
            out.type = JsonValue::Type::Object;
            SkipSpace();
            if (pos_ < text_.size() && text_[pos_] == L'}')
            {
                ++pos_;
                --depth_;
                return true;
            }
            for (;;)
            {
                SkipSpace();
                std::wstring name;
                if (!String(name)) return false;
                SkipSpace();
                if (pos_ >= text_.size() || text_[pos_] != L':') return false;
                ++pos_;
                SkipSpace();
                JsonValue member;
                if (!Value(member)) return false;
                out.object.emplace_back(std::move(name), std::move(member));
                SkipSpace();
                if (pos_ >= text_.size()) return false;
                if (text_[pos_] == L',')
                {
                    ++pos_;
                    continue;
                }
                if (text_[pos_] == L'}')
                {
                    ++pos_;
                    --depth_;
                    return true;
                }
                return false;
            }
        }
        if (c == L'[')
        {
            ++pos_;
            ++depth_;
            out.type = JsonValue::Type::Array;
            SkipSpace();
            if (pos_ < text_.size() && text_[pos_] == L']')
            {
                ++pos_;
                --depth_;
                return true;
            }
            for (;;)
            {
                SkipSpace();
                JsonValue item;
                if (!Value(item)) return false;
                out.array.push_back(std::move(item));
                SkipSpace();
                if (pos_ >= text_.size()) return false;
                if (text_[pos_] == L',')
                {
                    ++pos_;
                    continue;
                }
                if (text_[pos_] == L']')
                {
                    ++pos_;
                    --depth_;
                    return true;
                }
                return false;
            }
        }
        if (c == L'"')
        {
            out.type = JsonValue::Type::String;
            return String(out.text);
        }
        if (c == L't')
        {
            out.type = JsonValue::Type::Bool;
            out.boolean = true;
            return Literal(L"true");
        }
        if (c == L'f')
        {
            out.type = JsonValue::Type::Bool;
            out.boolean = false;
            return Literal(L"false");
        }
        if (c == L'n')
        {
            out.type = JsonValue::Type::Null;
            return Literal(L"null");
        }
        if (c == L'-' || (c >= L'0' && c <= L'9'))
        {
            const size_t start = pos_;
            while (pos_ < text_.size() &&
                   ((text_[pos_] >= L'0' && text_[pos_] <= L'9') || text_[pos_] == L'-' || text_[pos_] == L'+' ||
                    text_[pos_] == L'.' || text_[pos_] == L'e' || text_[pos_] == L'E'))
                ++pos_;
            out.type = JsonValue::Type::Number;
            out.text = text_.substr(start, pos_ - start);
            return true;
        }
        return false;
    }
};

std::wstring StripBom(std::wstring text)
{
    if (!text.empty() && text.front() == 0xFEFF) text.erase(text.begin());
    return text;
}

enum class Parsed { Ok, Invalid, Future };

// { "version": 1, "records": [ { "path", "desiredHidden", "wasHidden" }, ... ] }
Parsed ParseRecordsJson(const std::wstring& content, ShortcutScope scope, std::vector<StoredRecord>& records)
{
    JsonValue root;
    if (!JsonReader(StripBom(content)).Parse(root) || root.type != JsonValue::Type::Object)
        return Parsed::Invalid;

    const JsonValue* version = root.Find(L"version");
    if (!version || version->type != JsonValue::Type::Number) return Parsed::Invalid;
    const long value = wcstol(version->text.c_str(), nullptr, 10);
    if (value > kSchemaVersion) return Parsed::Future;
    if (value != kSchemaVersion) return Parsed::Invalid;

    const JsonValue* list = root.Find(L"records");
    if (!list || list->type != JsonValue::Type::Array) return Parsed::Invalid;

    std::vector<StoredRecord> parsed;
    parsed.reserve(list->array.size());
    for (const JsonValue& item : list->array)
    {
        if (item.type != JsonValue::Type::Object) return Parsed::Invalid;
        const JsonValue* path = item.Find(L"path");
        const JsonValue* desired = item.Find(L"desiredHidden");
        const JsonValue* was = item.Find(L"wasHidden");
        if (!path || path->type != JsonValue::Type::String || path->text.empty()) return Parsed::Invalid;
        if (!desired || desired->type != JsonValue::Type::Bool) return Parsed::Invalid;
        if (!was || was->type != JsonValue::Type::Bool) return Parsed::Invalid;

        StoredRecord record;
        record.path = path->text;
        record.key = NormalizePathKey(record.path);
        record.desiredHidden = desired->boolean;
        record.wasHidden = was->boolean;
        record.scope = scope;
        parsed.push_back(std::move(record));
    }
    records = std::move(parsed);
    return Parsed::Ok;
}

// { "version": 1, "language"?: string, "autostart": "...", "filter": "..." }
Parsed ParseSettingsJson(const std::wstring& content, AppSettings& settings)
{
    JsonValue root;
    if (!JsonReader(StripBom(content)).Parse(root) || root.type != JsonValue::Type::Object)
        return Parsed::Invalid;

    const JsonValue* version = root.Find(L"version");
    if (!version || version->type != JsonValue::Type::Number) return Parsed::Invalid;
    const long value = wcstol(version->text.c_str(), nullptr, 10);
    if (value > kSchemaVersion) return Parsed::Future;
    if (value != kSchemaVersion) return Parsed::Invalid;

    AppSettings parsed;
    if (const JsonValue* language = root.Find(L"language"))
    {
        if (language->type == JsonValue::Type::String) parsed.language = language->text;
        else if (language->type != JsonValue::Type::Null) return Parsed::Invalid;
    }
    if (const JsonValue* autostart = root.Find(L"autostart"))
    {
        if (autostart->type != JsonValue::Type::String) return Parsed::Invalid;
        if (autostart->text == L"once") parsed.autostart = AutostartMode::Once;
        else if (autostart->text == L"watch") parsed.autostart = AutostartMode::Watch;
        else if (autostart->text == L"silent") parsed.autostart = AutostartMode::Silent;
        else parsed.autostart = AutostartMode::Off;
    }
    if (const JsonValue* filter = root.Find(L"filter"))
    {
        if (filter->type != JsonValue::Type::String) return Parsed::Invalid;
        if (filter->text == L"hidden") parsed.filter = FilterMode::Hidden;
        else if (filter->text == L"uninstall") parsed.filter = FilterMode::Uninstall;
        else if (filter->text == L"user") parsed.filter = FilterMode::UserScope;
        else parsed.filter = FilterMode::None;
    }
    settings = parsed;
    return Parsed::Ok;
}

std::wstring EscapeJson(const std::wstring& text)
{
    std::wstring out;
    out.reserve(text.size() + 8);
    for (wchar_t ch : text)
    {
        switch (ch)
        {
        case L'"': out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\b': out += L"\\b"; break;
        case L'\f': out += L"\\f"; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (ch < 0x20)
            {
                wchar_t buffer[8]{};
                swprintf_s(buffer, L"\\u%04X", static_cast<unsigned>(ch));
                out += buffer;
            }
            else
            {
                out.push_back(ch);
            }
            break;
        }
    }
    return out;
}

std::wstring BuildRecordsJson(const std::vector<StoredRecord>& records)
{
    if (records.empty()) return L"{\n  \"version\": 1,\n  \"records\": []\n}\n";

    std::wstring out = L"{\n  \"version\": 1,\n  \"records\": [\n";
    for (size_t i = 0; i < records.size(); ++i)
    {
        const StoredRecord& record = records[i];
        out += L"    {\n      \"path\": \"";
        out += EscapeJson(record.path);
        out += L"\",\n      \"desiredHidden\": ";
        out += record.desiredHidden ? L"true" : L"false";
        out += L",\n      \"wasHidden\": ";
        out += record.wasHidden ? L"true" : L"false";
        out += L"\n    }";
        out += (i + 1 == records.size()) ? L"\n" : L",\n";
    }
    out += L"  ]\n}\n";
    return out;
}

std::wstring BuildSettingsJson(const AppSettings& settings)
{
    std::wstring out = L"{\n  \"version\": 1,\n";
    if (!settings.language.empty())
    {
        out += L"  \"language\": \"";
        out += EscapeJson(settings.language);
        out += L"\",\n";
    }
    const wchar_t* autostart = L"off";
    if (settings.autostart == AutostartMode::Once) autostart = L"once";
    else if (settings.autostart == AutostartMode::Watch) autostart = L"watch";
    else if (settings.autostart == AutostartMode::Silent) autostart = L"silent";
    out += L"  \"autostart\": \"";
    out += autostart;
    out += L"\",\n";

    const wchar_t* filter = L"none";
    if (settings.filter == FilterMode::Hidden) filter = L"hidden";
    else if (settings.filter == FilterMode::Uninstall) filter = L"uninstall";
    else if (settings.filter == FilterMode::UserScope) filter = L"user";
    out += L"  \"filter\": \"";
    out += filter;
    out += L"\"\n}\n";
    return out;
}

// Writes one JSON file through a private temp file, the way state.dat used to
// be written: the backup is only replaced by a primary that was loaded, and the
// new content is on disk and flushed before the old name is replaced.
bool WriteStateText(const std::wstring& path, const std::wstring& content, bool& loadedFromBackup)
{
    const std::string bytes = Narrow(content);
    const std::wstring temp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        LogLineF(L"Save failed: cannot create the temp file (err=%lu)", GetLastError());
        return false;
    }
    DWORD written = 0;
    const BOOL wrote = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    const BOOL flushed = FlushFileBuffers(file);
    CloseHandle(file);
    if (!wrote || !flushed || written != bytes.size())
    {
        DeleteFileW(temp.c_str());
        return false;
    }

    if (!loadedFromBackup && PathFileExistsW(path.c_str()))
    {
        if (!CopyFileW(path.c_str(), (path + L".bak").c_str(), FALSE))
            LogLineF(L"Backup not refreshed, keeping the old one (err=%lu)", GetLastError());
    }

    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        DeleteFileW(temp.c_str());
        return false;
    }
    loadedFromBackup = false;
    return true;
}

// Tries the primary, then its .bak. "Missing" (both absent) is the first run and
// is not an error. failed=true means: do not write over what is there.
// parse returns 1 for a good file, 2 for a file from a newer program version
// (read it never, overwrite it never) and 0 for a damaged one.
template <typename Parse>
bool LoadWithBackup(const std::wstring& path, Parse parse, bool& fromBackup, bool& failed)
{
    fromBackup = false;
    failed = false;

    auto tryFile = [&](const std::wstring& file) -> int {
        std::string raw;
        if (!ReadWholeFile(file, raw)) return 0;
        return parse(Widen(raw));
    };

    if (PathFileExistsW(path.c_str()))
    {
        const int primary = tryFile(path);
        if (primary == 1) return true;
        if (primary == 2)
        {
            failed = true;
            LogLineF(L"State file is from a newer version; leaving it alone: %s", path.c_str());
            return false;
        }
        const std::wstring backup = path + L".bak";
        if (PathFileExistsW(backup.c_str()) && tryFile(backup) == 1)
        {
            fromBackup = true;
            LogLineF(L"State file recovered from the backup: %s", path.c_str());
            return true;
        }
        failed = true;
        LogLineF(L"State file and backup cannot be read: %s", path.c_str());
        return false;
    }

    const std::wstring backup = path + L".bak";
    if (PathFileExistsW(backup.c_str()))
    {
        if (tryFile(backup) == 1)
        {
            fromBackup = true;
            LogLineF(L"Recovered the state file from its backup: %s", path.c_str());
            return true;
        }
        failed = true;
        return false;
    }
    return true;  // first run
}

}  // namespace

std::wstring UserRecordsFilePath()
{
    return JoinPath(GetDataDir(), L"user-records.json");
}

std::wstring MachineRecordsFilePath()
{
    return JoinPath(GetMachineDataDir(), L"machine-records.json");
}

std::wstring SettingsFilePath()
{
    return JoinPath(GetDataDir(), L"settings.json");
}

bool ReadRecordsFile(const std::wstring& path, ShortcutScope scope, std::vector<StoredRecord>& records)
{
    std::string raw;
    if (!ReadWholeFile(path, raw)) return false;
    return ParseRecordsJson(Widen(raw), scope, records) == Parsed::Ok;
}

bool WriteRecordsFile(const std::wstring& path, const std::vector<StoredRecord>& records)
{
    std::vector<StoredRecord> sorted = records;
    std::sort(sorted.begin(), sorted.end(),
              [](const StoredRecord& a, const StoredRecord& b) { return a.key < b.key; });
    bool loadedFromBackup = false;
    return WriteStateText(path, BuildRecordsJson(sorted), loadedFromBackup);
}

namespace {
// A byte-range lock cannot be taken twice by the same process, while the mutex is
// recursive. Undo takes a lock and then calls the toggle path, which takes one
// again, so nested transactions on one thread share the outermost file lock.
thread_local int gLockDepth = 0;
}  // namespace

StateLock::StateLock()
{
    const std::wstring mutexName = std::wstring(L"Local\\NoUninstallIcon.StateFile") + TestIpcSuffix();
    mutex_ = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (!mutex_)
    {
        LogLineF(L"state lock: cannot create (err=%lu)", GetLastError());
        return;
    }
    const DWORD wait = WaitForSingleObject(mutex_, 2500);
    held_ = (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED);
    if (!held_)
    {
        LogLineF(L"state lock: not acquired (%lu)", wait);
        CloseHandle(mutex_);
        mutex_ = nullptr;
        return;
    }

    if (gLockDepth++ > 0) return;  // an enclosing transaction already holds the file lock

    // The mutex is per-session, and the data is per-user: a second session, or a
    // portable copy used from another machine, would not be excluded by it.
    // A byte-range lock on a file next to the state covers all of those cases.
    const std::wstring lockPath = JoinPath(GetDataDir(), L"state.lock");
    lockFile_ = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    ownsLockFile_ = (lockFile_ != INVALID_HANDLE_VALUE);
    if (ownsLockFile_)
    {
        OVERLAPPED overlay{};
        for (int attempt = 0; attempt < 25 && !fileLocked_; ++attempt)
        {
            fileLocked_ = LockFileEx(lockFile_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                                     &overlay) != 0;
            if (!fileLocked_) Sleep(100);
        }
    }
    if (!fileLocked_)
    {
        // Best effort: the in-session mutex still applies, and a read-only data
        // directory must not make the whole program stop working.
        LogLineF(L"state lock: no file lock (err=%lu), relying on the session mutex", GetLastError());
    }
}

StateLock::~StateLock()
{
    // Release what this object actually owns, not whatever the thread's depth
    // happens to be: that keeps a non-nested future use from leaking the lock.
    if (ownsLockFile_)
    {
        if (fileLocked_)
        {
            OVERLAPPED overlay{};
            UnlockFileEx(lockFile_, 0, 1, 0, &overlay);
        }
        if (lockFile_ != INVALID_HANDLE_VALUE) CloseHandle(lockFile_);
        lockFile_ = nullptr;
        ownsLockFile_ = false;
    }
    if (held_)
    {
        --gLockDepth;
        ReleaseMutex(mutex_);
    }
    if (mutex_) CloseHandle(mutex_);
}

bool Store::Load()
{
    records_.clear();
    settings_ = AppSettings{};
    readOnly_ = false;
    loadedUserFromBackup_ = false;
    loadedMachineFromBackup_ = false;
    loadedSettingsFromBackup_ = false;

    bool anyFailed = false;

    // The path decides the scope; the file a record happened to be in is only
    // where it was stored. A record found in the wrong file is corrected here
    // (and written to the right file by the next Save).
    const auto correctScopes = [](std::vector<StoredRecord>& records) {
        for (StoredRecord& record : records)
        {
            const std::optional<ShortcutScope> actual = StartMenuScopeOfPath(record.path);
            if (!actual || *actual == record.scope) continue;
            LogLineF(L"Record is in the wrong records file for its path; using the path's scope: %s",
                     record.path.c_str());
            record.scope = *actual;
        }
    };

    std::vector<StoredRecord> userRecords;
    bool userFailed = false;
    auto parseUser = [&](const std::wstring& content) {
        std::vector<StoredRecord> parsed;
        const Parsed result = ParseRecordsJson(content, ShortcutScope::User, parsed);
        if (result == Parsed::Future) return 2;
        if (result != Parsed::Ok) return 0;
        correctScopes(parsed);
        userRecords = std::move(parsed);
        return 1;
    };
    LoadWithBackup(UserRecordsFilePath(), parseUser, loadedUserFromBackup_, userFailed);
    anyFailed = anyFailed || userFailed;

    std::vector<StoredRecord> machineRecords;
    bool machineFailed = false;
    auto parseMachine = [&](const std::wstring& content) {
        std::vector<StoredRecord> parsed;
        const Parsed result = ParseRecordsJson(content, ShortcutScope::Machine, parsed);
        if (result == Parsed::Future) return 2;
        if (result != Parsed::Ok) return 0;
        correctScopes(parsed);
        machineRecords = std::move(parsed);
        return 1;
    };
    LoadWithBackup(MachineRecordsFilePath(), parseMachine, loadedMachineFromBackup_, machineFailed);
    anyFailed = anyFailed || machineFailed;

    AppSettings parsedSettings;
    bool settingsFailed = false;
    auto parseSettings = [&](const std::wstring& content) {
        AppSettings parsed;
        const Parsed result = ParseSettingsJson(content, parsed);
        if (result == Parsed::Future) return 2;
        if (result != Parsed::Ok) return 0;
        parsedSettings = parsed;
        return 1;
    };
    LoadWithBackup(SettingsFilePath(), parseSettings, loadedSettingsFromBackup_, settingsFailed);
    anyFailed = anyFailed || settingsFailed;

    records_ = std::move(userRecords);
    records_.insert(records_.end(), machineRecords.begin(), machineRecords.end());
    if (!settingsFailed) settings_ = parsedSettings;

    if (anyFailed)
    {
        readOnly_ = true;
        LogLine(L"State files could not be read; leaving every file alone");
        return false;
    }
    return true;
}

bool Store::Save()
{
    if (readOnly_)
    {
        LogLine(L"Refusing to save over an unreadable state file");
        return false;
    }

    // The state lock around this call is per account, while machine-records.json is
    // shared. Accepted limitation, not a bug to fix casually: two accounts saving at
    // the same time could lose an all-users record; a desktop has only one active
    // interactive session, and watchers never call Save. See docs/architecture.md,
    // "Transactions: the state lock".

    if (!EnsureDirectory(GetDataDir())) return false;
    if (!EnsureDirectory(GetMachineDataDir())) return false;

    std::vector<StoredRecord> userRecords;
    std::vector<StoredRecord> machineRecords;
    for (const StoredRecord& record : records_)
    {
        if (record.scope == ShortcutScope::Machine) machineRecords.push_back(record);
        else userRecords.push_back(record);
    }
    const auto byKey = [](const StoredRecord& a, const StoredRecord& b) { return a.key < b.key; };
    std::sort(userRecords.begin(), userRecords.end(), byKey);
    std::sort(machineRecords.begin(), machineRecords.end(), byKey);

    if (!WriteStateText(SettingsFilePath(), BuildSettingsJson(settings_), loadedSettingsFromBackup_)) return false;
    if (!WriteStateText(MachineRecordsFilePath(), BuildRecordsJson(machineRecords), loadedMachineFromBackup_))
        return false;
    if (!WriteStateText(UserRecordsFilePath(), BuildRecordsJson(userRecords), loadedUserFromBackup_)) return false;
    return true;
}

StoredRecord* Store::Find(const std::wstring& key)
{
    for (auto& record : records_)
        if (record.key == key) return &record;
    return nullptr;
}

const StoredRecord* Store::Find(const std::wstring& key) const
{
    for (const auto& record : records_)
        if (record.key == key) return &record;
    return nullptr;
}

StoredRecord& Store::Ensure(const std::wstring& key, ShortcutScope scope)
{
    if (StoredRecord* existing = Find(key)) return *existing;
    StoredRecord record;
    record.key = key;
    record.scope = scope;
    records_.push_back(std::move(record));
    return records_.back();
}

void Store::Erase(const std::wstring& key)
{
    records_.erase(std::remove_if(records_.begin(), records_.end(),
                                  [&](const StoredRecord& record) { return record.key == key; }),
                   records_.end());
}
