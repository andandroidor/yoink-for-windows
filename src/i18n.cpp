#include "i18n.h"

namespace fdrag {

struct StringEntry { const wchar_t* zh; const wchar_t* en; };

static const StringEntry kStrings[] = {
#define FDRAG_ENTRY(id, zh, en) {zh, en},
    FDRAG_STRINGS(FDRAG_ENTRY)
#undef FDRAG_ENTRY
};
static_assert(sizeof(kStrings) / sizeof(kStrings[0]) == static_cast<size_t>(StrId::Count),
              "Localization table size mismatch");

const wchar_t* Tr(StrId id) {
    size_t idx = static_cast<size_t>(id);
    if (idx >= static_cast<size_t>(StrId::Count)) return L"";
    const StringEntry& e = kStrings[idx];
    return g_app.settings.language == Language::English ? e.en : e.zh;
}

std::wstring TrFmt(StrId id, const std::wstring& arg) {
    std::wstring t = Tr(id);
    size_t pos = t.find(L"%s");
    if (pos == std::wstring::npos) return t;
    return t.substr(0, pos) + arg + t.substr(pos + 2);
}

std::wstring GroupDisplayName(size_t count) {
    return std::to_wstring(count) + Tr(StrId::ItemsSuffix);
}

std::wstring ItemDisplayName(const ShelfItem& item) {
    if (item.paths.size() > 1) return GroupDisplayName(item.paths.size());
    return item.displayName;
}

} // namespace fdrag
