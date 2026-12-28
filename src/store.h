// Persistent state: which shortcuts this tool manages, plus settings.
//
// The records are split by scope, one JSON file each:
//   machine  %ProgramData%\NoUninstallIcon\machine-records.json   (all users)
//   user     %LOCALAPPDATA%\NoUninstallIcon\user-records.json     (this user)
// A portable copy (or the NOUI_DATA_DIR test override) keeps all of them
// beside one another in its data directory instead.
// Settings (language, autostart, filter) are per-user and live in settings.json.
#pragma once

#include "common.h"
#include "model.h"

struct StoredRecord
{
    std::wstring key;   // NormalizePathKey(path); derived, never written out
    std::wstring path;  // the shortcut's absolute path — the record's identity
    bool desiredHidden = false;
    bool wasHidden = false;  // the hidden bit before this tool first touched it
    ShortcutScope scope = ShortcutScope::User;  // which records file it belongs to
};

struct AppSettings
{
    std::wstring language;  // empty means "follow the system UI language"
    AutostartMode autostart = AutostartMode::Off;
    FilterMode filter = FilterMode::None;  // the funnel menu choice
};

// Held across a load-modify-save transaction so two processes cannot interleave:
// the window, the watcher and the command-line modes all take it, because a
// whole-file save from one of them would otherwise overwrite the others.
// The named mutex alone is per-session while the data is per-user, so a second
// session (or a portable copy on a share) is excluded by a file lock instead.
class StateLock
{
public:
    StateLock();
    ~StateLock();
    StateLock(const StateLock&) = delete;
    StateLock& operator=(const StateLock&) = delete;

    bool held() const { return held_; }

private:
    HANDLE mutex_ = nullptr;
    HANDLE lockFile_ = nullptr;
    bool ownsLockFile_ = false;
    bool fileLocked_ = false;
    bool held_ = false;
};

class Store
{
public:
    bool Load();
    bool Save();

    StoredRecord* Find(const std::wstring& key);
    const StoredRecord* Find(const std::wstring& key) const;
    // scope only matters when the record does not exist yet: it picks the file.
    StoredRecord& Ensure(const std::wstring& key, ShortcutScope scope);
    void Erase(const std::wstring& key);

    std::vector<StoredRecord>& Records() { return records_; }
    const std::vector<StoredRecord>& Records() const { return records_; }
    AppSettings& Settings() { return settings_; }
    const AppSettings& Settings() const { return settings_; }

private:
    // Set when a file on disk could not be read at all: saving then would
    // overwrite the only copy of what this tool hid, so nothing is written.
    bool readOnly_ = false;
    bool loadedUserFromBackup_ = false;
    bool loadedMachineFromBackup_ = false;
    bool loadedSettingsFromBackup_ = false;

    std::vector<StoredRecord> records_;
    AppSettings settings_;
};

// Each user's own shortcuts' records and settings live in GetDataDir().
std::wstring UserRecordsFilePath();
// The all-users shortcuts' records: ProgramData for an installed copy, the data
// directory itself for a portable copy or the NOUI_DATA_DIR override.
std::wstring MachineRecordsFilePath();
std::wstring SettingsFilePath();

// Reading/writing a records file at an arbitrary path — used by the
// machine-wide cleanup to reach the other accounts' user-records.json.
bool ReadRecordsFile(const std::wstring& path, ShortcutScope scope, std::vector<StoredRecord>& records);
bool WriteRecordsFile(const std::wstring& path, const std::vector<StoredRecord>& records);
