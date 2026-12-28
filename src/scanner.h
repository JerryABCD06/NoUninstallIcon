// Start menu enumeration and uninstall-entry classification.
#pragma once

#include "common.h"
#include "model.h"

#include <optional>

struct ScanOutcome
{
    std::vector<ShortcutItem> items;
    int skipped = 0;
};

// Walks both Start menu trees (per-user and all-users) and resolves every
// .lnk and .url into a ShortcutItem.
void ScanStartMenu(ScanOutcome& outcome);

// True when the display name or target looks like an uninstall entry.
bool LooksLikeUninstall(const std::wstring& displayName, const std::wstring& target,
                        const std::wstring& arguments);

// The scope of a Start menu path: User when it is under FOLDERID_Programs,
// Machine under FOLDERID_CommonPrograms (the NOUI_SCAN_ROOT fixture directory
// counts as the user root, exactly as the scanner treats it). nullopt when it
// is under neither or the known folders could not be read.
std::optional<ShortcutScope> StartMenuScopeOfPath(const std::wstring& path);

// Removes a leading or trailing uninstall word so sorting uses the app name.
std::wstring MakeSortName(const std::wstring& displayName);
