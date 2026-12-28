// String, path, registry and logging helpers.
#pragma once

#include "common.h"

std::wstring Widen(std::string_view text);
std::string Narrow(std::wstring_view text);

// printf-style formatting that always returns a std::wstring.
std::wstring Fmt(const wchar_t* format, ...);

// Returns a reference to a cached string; the buffer is valid for the lifetime
// of the process, so it is safe to hand to shell APIs without copying.
const std::wstring& GetExePath();
std::wstring GetExeDir();
std::wstring GetDataDir();
// Who the per-user state belongs to. Normally the process token's user; when a
// standard account elevated with another account's credentials ("borrowed
// shell": token user != the user logged on to this session), the session user,
// so settings, user records, Start menu and the sign-in task are theirs.
struct EffectiveUserInfo
{
    std::wstring tokenSid;    // the process token's user SID
    std::wstring sessionSid;  // the user logged on to this session (may be empty)
    std::wstring sid;         // the identity per-user state is keyed by
    std::wstring account;     // DOMAIN\user for that identity (task principal)
    std::wstring userName;    // bare user name, for the standard-account prompt
    std::wstring profileDir;  // profile root, filled only when borrowed
    bool borrowed = false;    // token user != session user
};
const EffectiveUserInfo& EffectiveUser();
// The signed-in user's Start menu Programs folder: the shell's known folder
// normally, or the session user's profile in the borrowed-shell case.
std::wstring EffectiveUserStartMenuRoot();
// Test hook (docs/testing.md): a suffix for this session's IPC object names so
// a test run can coexist with a real instance. Empty unless the test variable
// is set; when non-empty it includes the leading '-' separator.
std::wstring TestIpcSuffix();
// Where the all-users shortcuts' records live. ProgramData for an installed
// copy; the same directory as GetDataDir() for a portable copy (self-contained)
// and for the NOUI_DATA_DIR test override (so tests never touch ProgramData).
std::wstring GetMachineDataDir();
// True when a "portable" marker next to the executable selected the data folder.
bool IsPortableMode();
std::wstring JoinPath(const std::wstring& dir, const std::wstring& leaf);
std::wstring FileNameOf(const std::wstring& path);
std::wstring ExtensionOf(const std::wstring& path);

bool EnsureDirectory(const std::wstring& path);
// Deletes a directory and everything under it (only the named tree; reparse
// points are removed, never followed). True when the tree is gone.
bool RemoveDirectoryTree(const std::wstring& directory);
bool ReadWholeFile(const std::wstring& path, std::string& out);
bool WriteWholeFileAtomic(const std::wstring& path, std::string_view data);

bool RegReadDword(HKEY root, const wchar_t* subKey, const wchar_t* valueName, DWORD& out);
bool RegReadString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, std::wstring& out);
bool RegWriteDword(HKEY root, const wchar_t* subKey, const wchar_t* valueName, DWORD value);

bool IsSystemDarkMode();
// Makes classic Win32 pieces owned by this window (popup menus, tooltips) follow
// the same light/dark choice the window draws with.
void ApplyNativeDarkMode(HWND window, bool dark);
DWORD GetAccentColorBgra();
bool IsElevated();

// Off by default: the log is a debugging tool, so it is only written when it is
// enabled with --log or NOUI_LOG=1.
void SetLogEnabled(bool enabled);
bool LogEnabled();
void LogLine(const std::wstring& text);
void LogLineF(const wchar_t* format, ...);

std::wstring ToLower(std::wstring text);
std::wstring Trim(const std::wstring& text);
bool StartsWithI(std::wstring_view text, std::wstring_view prefix);
bool EndsWithI(std::wstring_view text, std::wstring_view suffix);
bool EqualsI(std::wstring_view a, std::wstring_view b);

// Absolute path used as the identity of a shortcut in the state database.
std::wstring NormalizePathKey(const std::wstring& path);

std::string WideToUtf8(std::wstring_view text);
