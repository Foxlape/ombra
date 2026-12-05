// The Russian table (ombra/i18n.h): every toast title and tray line has a translation, and the
// templates put their parts where Russian wants them. Ends in English so other tests stay English.
#include <doctest/doctest.h>

#include "ombra/i18n.h"
#include "ombra/save_toast.h"

#include <cstdlib>
#include <string>

namespace {

// LookupToastInfo's titles (toast_window.cpp), as written there.
const wchar_t* const kToastTitles[] = {
    L"Saving clip…",
    L"Clip saved",
    L"Clip not saved — see log",
    L"Nothing new to save",
    L"Output folder unavailable — clip saved to Videos\\Ombra",
    L"Trim saved",
    L"Trim replaced original",
    L"Trim saved, original kept",
    L"Trim not saved — see log",
    L"Screenshot not saved — see log",
    L"Output folder unavailable — screenshot saved to Videos\\Ombra",
    L"Buffer drive unavailable — recording to RAM",
    L"Recording",
    L"Saving recording…",
    L"Recording saved",
    L"Recording not saved — see log",
    L"Recording recovered after a crash",
    L"Bookmark added",
    L"Bookmarks mark a recording: start one first",
    L"Recording didn't start — see log",
    L"Buffer On",
    L"Buffer Off",
    L"GPU encoder failed — recording on the CPU",
    L"NVIDIA driver too old — recording on the CPU",
};

// The tray menu and its status line (tray.cpp).
const wchar_t* const kTrayStrings[] = {
    L"Save clip", L"Start recording", L"Stop recording", L"Instant Replay", L"Open clips folder",
    L"Settings", L"Install update {0}", L"Open Settings", L"Get logs", L"Exit",
    L"Recording {0}", L"Instant Replay off", L"Waiting for a game", L"{0} · last {1}",
    L"{0} s", L"{0} min", L"Logs saved", L"Attach the selected .zip to your report.", L"Couldn't save logs",
};

// OMBRA_UI_LANG overrides the setting; cleared for the test, put back after.
struct RussianUi {
    std::string saved;
    bool had = false;
    RussianUi() {
        char*  env = nullptr;
        size_t len = 0;
        if (_dupenv_s(&env, &len, "OMBRA_UI_LANG") == 0 && env) {
            had = true;
            saved = env;
        }
        free(env);
        _putenv_s("OMBRA_UI_LANG", "");
        ombra::SetUiLanguage("ru");
    }
    ~RussianUi() {
        ombra::SetUiLanguage("en");
        if (had) _putenv_s("OMBRA_UI_LANG", saved.c_str());
    }
};

}  // namespace

TEST_CASE("i18n: every toast title and tray string has a Russian translation") {
    for (const wchar_t* en : kToastTitles) {
        INFO(std::wstring(en));
        CHECK(ombra::HasRussian(en));
    }
    for (const wchar_t* en : kTrayStrings) {
        INFO(std::wstring(en));
        CHECK(ombra::HasRussian(en));
    }
}

TEST_CASE("i18n: Russian toast titles and lengths, English again after") {
    {
        RussianUi ru;
        REQUIRE(ombra::UiRussian());
        CHECK(std::wstring(ombra::Tr(L"Buffer On")) == L"Буфер включён");
        CHECK(ombra::SavedToastTitle({1, 30.0f}) == L"Сохранено: последние 30 с");
        CHECK(ombra::SavedToastTitle({1, 90.0f}) == L"Сохранено: последние 1 мин 30 с");
        CHECK(ombra::SavedToastTitle({2, 120.0f}) == L"Сохранено клипов: 2, последние 2 мин");
        CHECK(ombra::SavedToastTitle({1, 0.0f}) == L"Клип сохранён");
        CHECK(ombra::TrF(L"{0} {1} {2}", {L"ноя", L"25", L"14:30"}) == L"25 ноя 14:30");
        // Not in the table: the English itself.
        CHECK(std::wstring(ombra::Tr(L"no such string")) == L"no such string");
    }
    CHECK_FALSE(ombra::UiRussian());
    CHECK(ombra::SavedToastTitle({1, 30.0f}) == L"Saved last 30 s");
}
