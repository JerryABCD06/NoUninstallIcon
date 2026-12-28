#include "util.h"

#include <cstdarg>
#include <share.h>
#include <sys/stat.h>
#include <shlobj.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <uxtheme.h>

std::wstring Widen(std::string_view text)
{
    if (text.empty()) return {};
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0)
        count = MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0) return {};
    std::wstring result(static_cast<size_t>(count), L'\0');
    UINT cp = (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) > 0) ? CP_UTF8 : CP_ACP;
    MultiByteToWideChar(cp, 0, text.data(), static_cast<int>(text.size()), result.data(), count);
    return result;
}

std::string Narrow(std::wstring_view text)
{
    if (text.empty()) return {};
    int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string result(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), count, nullptr, nullptr);
    return result;
}

std::string WideToUtf8(std::wstring_view text) { return Narrow(text); }

std::wstring Fmt(const wchar_t* format, ...)
{
    va_list args;
    va_start(args, format);
    wchar_t stackBuffer[1024];
    int written = _vsnwprintf_s(stackBuffer, _TRUNCATE, format, args);
    va_end(args);
    if (written >= 0) return std::wstring(stackBuffer, static_cast<size_t>(written));

    va_start(args, format);
    int needed = _vscwprintf(format, args);
    va_end(args);
    if (needed <= 0) return {};
    std::wstring result(static_cast<size_t>(needed) + 1, L'\0');
    va_start(args, format);
    _vsnwprintf_s(result.data(), result.size(), _TRUNCATE, format, args);
    va_end(args);
    result.resize(static_cast<size_t>(needed));
    return result;
}

const std::wstring& GetExePath()
{
    static std::wstring cached;
    static bool ready = false;
    static const std::wstring kEmpty;

    if (ready) return cached;
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;)
    {
        DWORD written = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (written == 0)
        {
            ready = true;
            return kEmpty;
        }
        if (written < buffer.size() - 1)
        {
            buffer.resize(written);
            cached = std::move(buffer);
            ready = true;
            return cached;
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring GetExeDir()
{
    std::wstring path = GetExePath();
    size_t slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

namespace {

bool DirectoryIsWritable(const std::wstring& directory)
{
    std::wstring probe = JoinPath(directory, L".write-probe");
    HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    return true;
}

bool gPortable = false;

std::wstring SidToText(PSID sid)
{
    LPWSTR text = nullptr;
    std::wstring result;
    if (ConvertSidToStringSidW(sid, &text) && text)
    {
        result = text;
        LocalFree(text);
    }
    return result;
}

std::wstring ProfileDirForSid(const std::wstring& sid)
{
    const std::wstring key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\" + sid;
    HKEY handle = nullptr;
    std::wstring result;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, KEY_READ, &handle) == ERROR_SUCCESS)
    {
        wchar_t value[MAX_PATH * 2]{};
        DWORD bytes = sizeof(value);
        DWORD type = 0;
        if (RegQueryValueExW(handle, L"ProfileImagePath", nullptr, &type, reinterpret_cast<LPBYTE>(value), &bytes) ==
                ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ))
        {
            result = value;
            if (type == REG_EXPAND_SZ)
            {
                wchar_t expanded[MAX_PATH * 2]{};
                if (ExpandEnvironmentStringsW(value, expanded, ARRAYSIZE(expanded)) > 0) result = expanded;
            }
        }
        RegCloseKey(handle);
    }
    return result;
}

}  // namespace

const EffectiveUserInfo& EffectiveUser()
{
    static const EffectiveUserInfo cached = []() {
        EffectiveUserInfo info;

        // --- the process token's user ---
        HANDLE token = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        {
            DWORD needed = 0;
            GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
            std::vector<BYTE> buffer(needed);
            if (needed > 0 && GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed))
            {
                const TOKEN_USER* tokenUser = reinterpret_cast<const TOKEN_USER*>(buffer.data());
                info.tokenSid = SidToText(tokenUser->User.Sid);
                wchar_t name[256]{};
                wchar_t domain[256]{};
                DWORD nameLength = ARRAYSIZE(name);
                DWORD domainLength = ARRAYSIZE(domain);
                SID_NAME_USE use = SidTypeUnknown;
                if (LookupAccountSidW(nullptr, tokenUser->User.Sid, name, &nameLength, domain, &domainLength, &use))
                {
                    info.account = (domain[0] != L'\0' ? std::wstring(domain) + L"\\" : L"") + name;
                    info.userName = name;
                }
            }
            CloseHandle(token);
        }

        // --- the user logged on to this session ---
        DWORD sessionId = 0;
        if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId))
        {
            LPWSTR nameBuffer = nullptr;
            DWORD nameBytes = 0;
            if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSUserName, &nameBuffer, &nameBytes) &&
                nameBuffer && nameBuffer[0] != L'\0')
            {
                const std::wstring sessionUser = nameBuffer;
                WTSFreeMemory(nameBuffer);
                LPWSTR domainBuffer = nullptr;
                DWORD domainBytes = 0;
                std::wstring sessionDomain;
                if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSDomainName, &domainBuffer,
                                                &domainBytes) &&
                    domainBuffer)
                {
                    sessionDomain = domainBuffer;
                    WTSFreeMemory(domainBuffer);
                }
                const std::wstring lookup =
                    sessionDomain.empty() ? sessionUser : sessionDomain + L"\\" + sessionUser;
                BYTE sidBuffer[SECURITY_MAX_SID_SIZE]{};
                DWORD sidLength = sizeof(sidBuffer);
                wchar_t domain[256]{};
                DWORD domainLength = ARRAYSIZE(domain);
                SID_NAME_USE use = SidTypeUnknown;
                if (LookupAccountNameW(nullptr, lookup.c_str(), sidBuffer, &sidLength, domain, &domainLength, &use))
                {
                    info.sessionSid = SidToText(sidBuffer);
                    if (!info.sessionSid.empty() && !info.tokenSid.empty() && info.sessionSid != info.tokenSid)
                    {
                        info.borrowed = true;
                        info.sid = info.sessionSid;
                        info.account = lookup;
                        info.userName = sessionUser;
                        info.profileDir = ProfileDirForSid(info.sessionSid);
                    }
                }
            }
            else if (nameBuffer)
            {
                WTSFreeMemory(nameBuffer);
            }
        }

        if (!info.borrowed) info.sid = info.tokenSid;
        return info;
    }();
    return cached;
}

namespace {
}  // namespace

std::wstring EffectiveUserStartMenuRoot()
{
    const EffectiveUserInfo& user = EffectiveUser();
    if (user.borrowed && !user.profileDir.empty())
        return user.profileDir + L"\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs";
    PWSTR folder = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, KF_FLAG_DEFAULT, nullptr, &folder)) && folder)
        result = folder;
    if (folder) CoTaskMemFree(folder);
    return result;
}

std::wstring TestIpcSuffix()
{
    wchar_t value[64]{};
    const DWORD length = GetEnvironmentVariableW(L"NOUI_TEST_IPC_SUFFIX", value, ARRAYSIZE(value));
    if (length == 0 || length >= ARRAYSIZE(value)) return {};
    std::wstring suffix;
    for (const wchar_t ch : std::wstring(value))
    {
        if ((ch >= L'0' && ch <= L'9') || (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z') ||
            ch == L'-' || ch == L'_')
            suffix.push_back(ch);
    }
    if (suffix.empty()) return {};
    return L"-" + suffix;
}

bool IsPortableMode()
{
    GetDataDir();  // resolves the mode once
    return gPortable;
}

std::wstring GetDataDir()
{
    // Function-local statics are initialised exactly once even when the scan,
    // watch and UI threads race here.
    static const std::wstring cached = []() -> std::wstring {
        // 1. Explicit override, used by tests and by people who want the data elsewhere.
        wchar_t overridePath[MAX_PATH]{};
        DWORD overrideLength = GetEnvironmentVariableW(L"NOUI_DATA_DIR", overridePath, MAX_PATH);
        if (overrideLength > 0 && overrideLength < MAX_PATH) return overridePath;

        const std::wstring exeDir = GetExeDir();

        // 2. Portable mode: a "portable" file next to the executable keeps the
        //    records in <exe dir>\data instead of the user profile.
        if (!exeDir.empty() && PathFileExistsW(JoinPath(exeDir, L"portable").c_str()))
        {
            std::wstring portableDir = JoinPath(exeDir, L"data");
            if (EnsureDirectory(portableDir) && DirectoryIsWritable(portableDir))
            {
                gPortable = true;
                return portableDir;
            }
            // Read-only location (for example a CD): fall through to the profile.
        }

        // 2.5 A standard account that elevated with another account's credentials
        // ("borrowed shell"): per-user data belongs to the user logged on to this
        // session, not to the administrator who lent the token. GetDataDir is
        // only reached here when neither an override nor portable applies.
        if (EffectiveUser().borrowed && !EffectiveUser().profileDir.empty())
            return EffectiveUser().profileDir + L"\\AppData\\Local\\" + kAppDataFolder;

        // 3. Default: per-user application data.
        PWSTR localAppData = nullptr;
        std::wstring result;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &localAppData)) && localAppData)
            result = std::wstring(localAppData) + L"\\" + kAppDataFolder;
        CoTaskMemFree(localAppData);
        if (result.empty()) result = exeDir + L"\\" + kAppDataFolder;
        return result;
    }();
    return cached;
}

std::wstring GetMachineDataDir()
{
    static const std::wstring cached = []() -> std::wstring {
        const std::wstring userDir = GetDataDir();
        // Portable copies and the NOUI_DATA_DIR override keep both record files
        // in the one self-contained directory: nothing outside it is touched.
        if (IsPortableMode()) return userDir;
        wchar_t overridePath[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"NOUI_DATA_DIR", overridePath, MAX_PATH) > 0) return userDir;

        PWSTR programData = nullptr;
        std::wstring result;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_CREATE, nullptr, &programData)) &&
            programData)
            result = std::wstring(programData) + L"\\" + kAppDataFolder;
        CoTaskMemFree(programData);
        if (result.empty()) result = userDir;  // no ProgramData: stay with the user directory
        return result;
    }();
    return cached;
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& leaf)
{
    if (dir.empty()) return leaf;
    wchar_t last = dir.back();
    if (last == L'\\' || last == L'/') return dir + leaf;
    return dir + L"\\" + leaf;
}

std::wstring FileNameOf(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring ExtensionOf(const std::wstring& path)
{
    std::wstring name = FileNameOf(path);
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return {};
    return name.substr(dot);
}

bool EnsureDirectory(const std::wstring& path)
{
    if (path.empty()) return false;
    if (CreateDirectoryW(path.c_str(), nullptr)) return true;
    if (GetLastError() == ERROR_ALREADY_EXISTS) return true;
    // The parent may be missing too, so let the shell create the whole chain.
    const int result = SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
    return result == ERROR_SUCCESS || result == ERROR_ALREADY_EXISTS || result == ERROR_FILE_EXISTS;
}

bool ReadWholeFile(const std::wstring& path, std::string& out)
{
    out.clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart > 64ll * 1024 * 1024)
    {
        CloseHandle(file);
        return false;
    }
    out.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    bool ok = out.empty() || (ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) && read == out.size());
    CloseHandle(file);
    return ok;
}

bool WriteWholeFileAtomic(const std::wstring& path, std::string_view data)
{
    std::wstring temp = path + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = data.empty() || (WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size());
    ok = ok && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok)
    {
        DeleteFileW(temp.c_str());
        return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

bool RegReadDword(HKEY root, const wchar_t* subKey, const wchar_t* valueName, DWORD& out)
{
    DWORD type = 0, size = sizeof(DWORD), value = 0;
    if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_DWORD, &type, &value, &size) != ERROR_SUCCESS) return false;
    out = value;
    return true;
}

bool RegReadString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, std::wstring& out)
{
    DWORD type = 0, size = 0;
    if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_SZ, &type, nullptr, &size) != ERROR_SUCCESS || size == 0) return false;
    std::wstring buffer(size / sizeof(wchar_t) + 1, L'\0');
    if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_SZ, &type, buffer.data(), &size) != ERROR_SUCCESS) return false;
    buffer.resize(wcslen(buffer.c_str()));
    out = std::move(buffer);
    return true;
}

bool RegWriteDword(HKEY root, const wchar_t* subKey, const wchar_t* valueName, DWORD value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    LSTATUS status = RegSetValueExW(key, valueName, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

bool IsSystemDarkMode()
{
    DWORD light = 1;
    if (RegReadDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", light))
        return light == 0;
    return false;
}

namespace {

// The dark-mode entry points appeared in Windows 10 1809 (build 17763). Resolving
// an ordinal succeeds for whatever function happens to live in that slot, so on an
// older build the call would reach an unrelated export: the build has to be checked
// before anything is resolved at all.
bool DarkModeMenuApiAvailable()
{
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    static const bool available = []() {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return false;
        const auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
        if (!rtlGetVersion) return false;

        RTL_OSVERSIONINFOW info{};
        info.dwOSVersionInfoSize = sizeof(info);
        if (rtlGetVersion(&info) != 0) return false;  // STATUS_SUCCESS
        if (info.dwMajorVersion != 10) return info.dwMajorVersion > 10;
        return info.dwBuildNumber >= 17763;
    }();
    return available;
}

// The theme engine entry points that make classic Win32 popup menus follow the
// dark mode. They are exported by uxtheme.dll without names, so they can only be
// resolved by ordinal. Missing them is not an error: the menus simply stay light,
// which is what they did before.
struct UxthemeApi
{
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    // The export takes and returns a single byte, despite every header and sample
    // writing BOOL. Only the low byte is read on the way in, so the flag type here
    // is the honest one.
    using AllowDarkModeForWindowFn = bool(WINAPI*)(HWND, bool);
    using FlushMenuThemesFn = void(WINAPI*)();

    SetPreferredAppModeFn setPreferredAppMode = nullptr;
    AllowDarkModeForWindowFn allowDarkModeForWindow = nullptr;
    FlushMenuThemesFn flushMenuThemes = nullptr;
};

UxthemeApi& Uxtheme()
{
    // Function-local static: initialised exactly once, by whichever thread gets
    // here first, and never again.
    static UxthemeApi api = []() {
        UxthemeApi loaded;
        if (!DarkModeMenuApiAvailable()) return loaded;

        // The executable imports SetWindowTheme, so uxtheme is already loaded and
        // there is no reference to leak.
        HMODULE module = GetModuleHandleW(L"uxtheme.dll");
        if (!module) return loaded;

        loaded.setPreferredAppMode = reinterpret_cast<UxthemeApi::SetPreferredAppModeFn>(
            GetProcAddress(module, MAKEINTRESOURCEA(135)));
        loaded.allowDarkModeForWindow = reinterpret_cast<UxthemeApi::AllowDarkModeForWindowFn>(
            GetProcAddress(module, MAKEINTRESOURCEA(133)));
        loaded.flushMenuThemes = reinterpret_cast<UxthemeApi::FlushMenuThemesFn>(
            GetProcAddress(module, MAKEINTRESOURCEA(136)));
        return loaded;
    }();
    return api;
}

}  // namespace

void ApplyNativeDarkMode(HWND window, bool dark)
{
    if (!window) return;
    UxthemeApi& api = Uxtheme();

    // Without the theme-engine entry points there is nothing to do: leave the
    // window unthemed, exactly as it was before this existed.
    if (!api.allowDarkModeForWindow) return;

    // Force the mode this program already computed from the same registry value
    // (AppsUseLightTheme). AllowDark (1) was tried first: a watcher running since
    // logon kept a light tray menu after the system went dark, even though the
    // mode was re-applied before every menu. ForceDark (2) / ForceLight (3) at
    // that same point makes the already-running process follow, measured.
    if (api.setPreferredAppMode) api.setPreferredAppMode(dark ? 2 : 3);
    api.allowDarkModeForWindow(window, dark);

    // Light mode passes null, which removes the theme association instead of
    // pinning one to a window that had none before this existed.
    SetWindowTheme(window, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
    if (api.flushMenuThemes) api.flushMenuThemes();
}

DWORD GetAccentColorBgra()
{
    DWORD packed = 0;  // 0xAABBGGRR as stored under DWM
    if (RegReadDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", packed))
    {
        BYTE a = static_cast<BYTE>((packed >> 24) & 0xFF);
        BYTE b = static_cast<BYTE>((packed >> 16) & 0xFF);
        BYTE g = static_cast<BYTE>((packed >> 8) & 0xFF);
        BYTE r = static_cast<BYTE>(packed & 0xFF);
        return (static_cast<DWORD>(a) << 24) | (static_cast<DWORD>(r) << 16) | (static_cast<DWORD>(g) << 8) | b;
    }
    return 0xFFB85F00;  // 0x005FB8 as 0xAARRGGBB
}

bool IsElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    bool elevated = GetTokenInformation(token, TokenElevation, &elevation, size, &size) && elevation.TokenIsElevated;
    CloseHandle(token);
    return elevated;
}

namespace { std::atomic<bool> gLogEnabled{false}; }

void SetLogEnabled(bool enabled)
{
    gLogEnabled.store(enabled);
}

bool LogEnabled()
{
    return gLogEnabled.load();
}

void LogLine(const std::wstring& text)
{
    if (!gLogEnabled.load()) return;
    static std::mutex mutex;
    std::lock_guard<std::mutex> guard(mutex);

    static bool prepared = false;
    static std::wstring logPath;
    if (!prepared)
    {
        std::wstring dir = GetDataDir();
        EnsureDirectory(dir);
        logPath = JoinPath(dir, L"log.txt");
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (GetFileAttributesExW(logPath.c_str(), GetFileExInfoStandard, &info) &&
            info.nFileSizeHigh == 0 && info.nFileSizeLow > 1024 * 1024)
        {
            DeleteFileW(logPath.c_str());
        }
        prepared = true;
    }

    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::wstring line = Fmt(L"%04u-%02u-%02u %02u:%02u:%02u  %s\r\n", now.wYear, now.wMonth, now.wDay,
                            now.wHour, now.wMinute, now.wSecond, text.c_str());
    std::string utf8 = Narrow(line);
    FILE* file = nullptr;
    if (_wfopen_s(&file, logPath.c_str(), L"ab") == 0 && file)
    {
        fwrite(utf8.data(), 1, utf8.size(), file);
        fclose(file);
    }
}

void LogLineF(const wchar_t* format, ...)
{
    va_list args;
    va_start(args, format);
    wchar_t buffer[2048];
    _vsnwprintf_s(buffer, _TRUNCATE, format, args);
    va_end(args);
    LogLine(buffer);
}

std::wstring ToLower(std::wstring text)
{
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}

std::wstring Trim(const std::wstring& text)
{
    size_t begin = 0, end = text.size();
    while (begin < end && iswspace(text[begin])) ++begin;
    while (end > begin && iswspace(text[end - 1])) --end;
    return text.substr(begin, end - begin);
}

bool StartsWithI(std::wstring_view text, std::wstring_view prefix)
{
    if (text.size() < prefix.size()) return false;
    return CompareStringOrdinal(text.data(), static_cast<int>(prefix.size()), prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
}

bool EndsWithI(std::wstring_view text, std::wstring_view suffix)
{
    if (text.size() < suffix.size()) return false;
    return CompareStringOrdinal(text.data() + (text.size() - suffix.size()), static_cast<int>(suffix.size()),
                                suffix.data(), static_cast<int>(suffix.size()), TRUE) == CSTR_EQUAL;
}

bool EqualsI(std::wstring_view a, std::wstring_view b)
{
    if (a.size() != b.size()) return false;
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring NormalizePathKey(const std::wstring& path)
{
    if (path.empty()) return {};
    std::wstring full(MAX_PATH * 2, L'\0');
    DWORD written = GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
    if (written == 0)
    {
        full = path;
    }
    else if (written >= full.size())
    {
        full.resize(written + 1);
        GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
    }
    full.resize(wcslen(full.c_str()));
    while (full.size() > 3 && (full.back() == L'\\' || full.back() == L'/')) full.pop_back();
    return ToLower(full);
}

bool RemoveDirectoryTree(const std::wstring& directory)
{
    if (directory.empty()) return true;
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
    {
        SetFileAttributesW(directory.c_str(), FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(directory.c_str()) != 0;
    }

    const std::wstring pattern = JoinPath(directory, L"*");
    WIN32_FIND_DATAW data{};
    HANDLE search = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                                     FIND_FIRST_EX_LARGE_FETCH);
    if (search != INVALID_HANDLE_VALUE)
    {
        do
        {
            const std::wstring name = data.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring full = JoinPath(directory, name);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            {
                if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                    RemoveDirectoryW(full.c_str());  // remove the link itself, never follow it
                else
                    RemoveDirectoryTree(full);
            }
            else
            {
                SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(full.c_str());
            }
        } while (FindNextFileW(search, &data));
        FindClose(search);
    }

    SetFileAttributesW(directory.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (RemoveDirectoryW(directory.c_str())) return true;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}
