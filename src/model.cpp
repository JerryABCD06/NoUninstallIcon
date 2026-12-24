#include "model.h"

#include "i18n.h"
#include "util.h"

namespace {

int CompareNatural(const std::wstring& a, const std::wstring& b)
{
    int result = CompareStringEx(i18n::LocaleName(), SORT_DIGITSASNUMBERS, a.c_str(), -1, b.c_str(), -1,
                                 nullptr, nullptr, 0);
    // CompareStringEx returns 0 on failure. Mapping that to a comparison result
    // would break the strict weak ordering std::stable_sort requires.
    if (result == 0) return 0;
    return result - CSTR_EQUAL;
}

bool ContainsI(const std::wstring& haystack, const std::wstring& needle)
{
    if (needle.empty()) return true;
    return StrStrIW(haystack.c_str(), needle.c_str()) != nullptr;
}

void SortGroup(std::vector<int>& group, const std::vector<ShortcutItem>& items)
{
    std::stable_sort(group.begin(), group.end(), [&items](int left, int right) {
        const auto& a = items[left];
        const auto& b = items[right];
        int compared = CompareNatural(a.sortName, b.sortName);
        if (compared != 0) return compared < 0;
        compared = CompareNatural(a.displayName, b.displayName);
        if (compared != 0) return compared < 0;
        return CompareStringOrdinal(a.key.c_str(), -1, b.key.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
}

}  // namespace

int FilterGroupCount(FilterMode filter)
{
    switch (filter)
    {
    case FilterMode::Hidden:
        return 3;  // 已隐藏 / 被其他方式隐藏 / 其他快捷方式
    case FilterMode::Uninstall:
        return 2;  // 卸载类 / 其他快捷方式
    case FilterMode::UserScope:
        return 3;  // 当前用户 / 所有用户 / 其他快捷方式
    case FilterMode::None:
    default:
        return 1;  // 快捷方式
    }
}

int FilterGroupOf(const ShortcutItem& item, FilterMode filter)
{
    switch (filter)
    {
    case FilterMode::Hidden:
        // The same three states StateWord gives to a row: hidden by this tool,
        // hidden by something else, visible.
        if (item.managed && item.desiredHidden) return 0;
        if (item.hiddenOnDisk) return 1;
        return 2;
    case FilterMode::Uninstall:
        return item.isUninstall ? 0 : 1;
    case FilterMode::UserScope:
        if (item.scope == ShortcutScope::User) return 0;
        if (item.scope == ShortcutScope::Machine) return 1;
        return 2;
    case FilterMode::None:
    default:
        return 0;
    }
}

void Model::Recompute()
{
    managedCount = 0;
    externalHiddenCount = 0;
    for (const auto& item : items)
    {
        if (item.managed)
            ++managedCount;
        else if (item.hiddenOnDisk)
            ++externalHiddenCount;
    }

    const int groupCount = FilterGroupCount(filter);
    std::vector<std::vector<int>> groups(groupCount);
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
    {
        const auto& item = items[i];
        if (!query.empty())
        {
            if (!ContainsI(item.displayName, query) && !ContainsI(item.target, query) &&
                !ContainsI(item.path, query))
                continue;
        }
        groups[FilterGroupOf(item, filter)].push_back(i);
    }

    rows.clear();
    groupCounts.assign(groupCount, 0);
    for (int group = 0; group < groupCount; ++group)
    {
        SortGroup(groups[group], items);
        groupCounts[group] = static_cast<int>(groups[group].size());
        rows.insert(rows.end(), groups[group].begin(), groups[group].end());
    }
}

const ShortcutItem* Model::At(int row) const
{
    if (row < 0 || row >= static_cast<int>(rows.size())) return nullptr;
    return &items[rows[row]];
}

bool Model::IsUninstallRow(int row) const
{
    const ShortcutItem* item = At(row);
    return item && item->isUninstall;
}

int Model::GroupOfRow(int row) const
{
    const ShortcutItem* item = At(row);
    return item ? FilterGroupOf(*item, filter) : -1;
}

bool Model::IsGroupStart(int row) const
{
    if (row <= 0) return true;
    return GroupOfRow(row) != GroupOfRow(row - 1);
}
