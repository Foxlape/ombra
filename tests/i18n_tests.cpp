// The UI language (ombra/i18n.h): English falls through untouched, Russian comes from the tables,
// templates keep their placeholders. Every test leaves the process in English, as the rest of the
// suite expects.

#include <doctest/doctest.h>

#include "ombra/i18n.h"

#include <windows.h>

#include <string>

namespace ombra::test {

namespace {

// Russian for the scope of a test, whatever OMBRA_UI_LANG says; English again after.
struct RussianUi {
    std::wstring saved;
    bool         had = false;
    RussianUi() {
        wchar_t buf[64] = {};
        had = GetEnvironmentVariableW(L"OMBRA_UI_LANG", buf, 64) > 0;
        saved = buf;
        SetEnvironmentVariableW(L"OMBRA_UI_LANG", nullptr);
        SetUiLanguage("ru");
    }
    ~RussianUi() {
        SetEnvironmentVariableW(L"OMBRA_UI_LANG", had ? saved.c_str() : nullptr);
        SetUiLanguage("en");
    }
};

}  // namespace

TEST_CASE("i18n: English passes through; Russian comes from the table, unknown text stays English") {
    SetUiLanguage("en");
    CHECK_FALSE(UiRussian());
    CHECK(std::wstring(Tr(L"Record")) == L"Record");
    {
        RussianUi ru;
        CHECK(UiRussian());
        CHECK(std::wstring(Tr(L"Record")) == L"Запись");
        CHECK(std::wstring(Tr(L"No such string in any table")) == L"No such string in any table");
        CHECK(Tr(std::wstring(L"Record")) == L"Запись");
    }
    CHECK_FALSE(UiRussian());
    CHECK(RussianEntryCount() > 100);
}

TEST_CASE("i18n: TrF fills every placeholder, in the translation's own order") {
    SetUiLanguage("en");
    CHECK(TrF(L"{0} of {1}", {L"3", L"7"}) == L"3 of 7");
    CHECK(TrF(L"{0} and {0}", {L"x"}) == L"x and x");
    CHECK(TrF(L"no placeholders", {L"unused"}) == L"no placeholders");
}

}  // namespace ombra::test
