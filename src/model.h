// Data model shared by the scanner, the state store and the UI.
#pragma once

#include "common.h"

enum class ShortcutScope
{
    User,
    Machine,
};

enum class ShortcutKind
{
    Link,
    Url,
};

enum class AutostartMode
{
    Off,
    Once,
    Watch,
    Silent,  // watch without a tray icon
};

// The funnel menu: which partitioning the list uses. None is one flat group
// ("快捷方式"); every other mode puts each item in exactly one group of its own.
enum class FilterMode
{
    None,       // one group: every shortcut
    Hidden,     // 已隐藏 / 被其他方式隐藏 / 其他快捷方式
    Uninstall,  // 卸载类 / 其他快捷方式
    UserScope,  // 当前用户（…） / 所有用户 / 其他快捷方式
};

struct ShortcutItem
{
    std::wstring path;         // absolute path on disk
    std::wstring key;          // normalised identity used in the state file
    std::wstring displayName;  // file name without extension
    std::wstring sortName;     // display name with a leading uninstall word removed
    std::wstring target;       // resolved target path, or the URL
    std::wstring arguments;
    std::wstring description;
    ShortcutScope scope = ShortcutScope::User;
    ShortcutKind kind = ShortcutKind::Link;
    bool hiddenOnDisk = false;   // FILE_ATTRIBUTE_HIDDEN is set right now
    bool managed = false;        // recorded by this tool
    bool desiredHidden = false;  // the recorded intent
    bool isUninstall = false;
};

struct Model
{
    std::vector<ShortcutItem> items;
    std::vector<int> rows;  // filtered + grouped + sorted item indices
    std::wstring query;
    std::wstring statusText;
    FilterMode filter = FilterMode::None;
    std::vector<int> groupCounts;  // rows per group under `filter` (after `query`)
    bool loading = true;
    bool scanFailed = false;

    int managedCount = 0;
    int externalHiddenCount = 0;

    void Recompute();
    int RowCount() const { return static_cast<int>(rows.size()); }
    const ShortcutItem* At(int row) const;
    bool IsUninstallRow(int row) const;
    int GroupOfRow(int row) const;  // -1 when out of range
    bool IsGroupStart(int row) const;
};

// The group an item belongs to under a filter; group 0 is the first section.
int FilterGroupOf(const ShortcutItem& item, FilterMode filter);
// How many group kinds a filter has (the last one is always 其他快捷方式 except None).
int FilterGroupCount(FilterMode filter);
