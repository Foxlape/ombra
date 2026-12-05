#include "ombra/i18n.h"

#include <windows.h>

#include <cstdlib>
#include <string_view>
#include <unordered_map>

namespace ombra {

namespace {

struct Entry {
    const wchar_t* en;
    const wchar_t* ru;
};

// English -> Russian. One entry per distinct English string; kept in i18n_ru.inc so additions
// don't churn this file.
constexpr Entry kRussian[] = {
#include "ombra/i18n_ru.inc"
#include "ombra/i18n_ru_settings.inc"
};

const std::unordered_map<std::wstring_view, const wchar_t*>& RussianTable() {
    static const auto table = [] {
        std::unordered_map<std::wstring_view, const wchar_t*> t;
        t.reserve(std::size(kRussian));
        for (const Entry& e : kRussian) t.emplace(e.en, e.ru);
        return t;
    }();
    return table;
}

bool g_russian = false;

}  // namespace

void SetUiLanguage(const std::string& setting) {
    std::string lang = setting;
    char env[16] = {};
    if (GetEnvironmentVariableA("OMBRA_UI_LANG", env, sizeof(env)) > 0 && env[0]) lang = env;
    if (lang == "ru") g_russian = true;
    else if (lang == "en") g_russian = false;
    else g_russian = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
}

bool UiRussian() { return g_russian; }

const wchar_t* Tr(const wchar_t* en) {
    if (!g_russian || !en) return en;
    const auto& t = RussianTable();
    const auto it = t.find(en);
    return it == t.end() ? en : it->second;
}

std::wstring Tr(const std::wstring& en) {
    if (!g_russian) return en;
    const auto& t = RussianTable();
    const auto it = t.find(en);
    return it == t.end() ? en : std::wstring(it->second);
}

std::wstring TrF(const wchar_t* en, std::initializer_list<std::wstring> args) {
    std::wstring out = Tr(en);
    size_t i = 0;
    for (const std::wstring& a : args) {
        const std::wstring key = L"{" + std::to_wstring(i++) + L"}";
        for (size_t at = out.find(key); at != std::wstring::npos; at = out.find(key, at + a.size()))
            out.replace(at, key.size(), a);
    }
    return out;
}

size_t RussianEntryCount() { return std::size(kRussian); }
bool   HasRussian(const wchar_t* en) { return RussianTable().count(en) != 0; }

}  // namespace ombra
