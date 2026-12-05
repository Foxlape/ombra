// The UI language (ombra/i18n.h): English falls through untouched, Russian comes from the tables,
// templates keep their placeholders. Every test leaves the process in English, as the rest of the
// suite expects.

#include <doctest/doctest.h>

#include "ombra-ui/screens.h"        // FrameNotice
#include "ombra-ui/toast_window.h"   // ToastEventNames, ToastCardFor
#include "ombra-ui/ui/containers.h"  // ToastCard
#include "ombra-ui/ui/disk_location.h"
#include "ombra-ui/ui/widget.h"      // FormatMemory
#include "ombra/engine_pipe.h"       // TrayTooltip
#include "ombra/i18n.h"
#include "ombra/save_toast.h"

#include <windows.h>

#include <string>
#include <vector>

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

TEST_CASE("i18n: every toast's headline and detail line has a Russian translation") {
    SetUiLanguage("en");
    struct Lines { std::wstring event, title, detail; };
    std::vector<Lines> english;
    for (const std::wstring& e : ombra_ui::ToastEventNames()) {
        ombra_ui::ToastCard card;
        REQUIRE(ombra_ui::ToastCardFor(e, &card));
        english.push_back({e, card.title, card.detail});
    }
    REQUIRE(english.size() > 20);
    {
        RussianUi ru;
        for (const Lines& l : english) {
            CAPTURE(l.event);
            CHECK(HasRussian(l.title.c_str()));
            if (!l.detail.empty()) CHECK(HasRussian(l.detail.c_str()));
            ombra_ui::ToastCard card;
            REQUIRE(ombra_ui::ToastCardFor(l.event, &card));
            CHECK(card.title == Tr(l.title));
            CHECK(card.detail == Tr(l.detail));
        }
    }
    ombra_ui::ToastCard card;
    REQUIRE(ombra_ui::ToastCardFor(L"save_failed", &card));
    CHECK(card.title == L"Clip not saved");  // English again
}

TEST_CASE("i18n: the tray menu, its status line and its tooltip have Russian translations") {
    // tray.cpp's menu items and status line, as written there.
    for (const wchar_t* s : {L"Save clip", L"Instant Replay", L"Open clips folder", L"Settings", L"Install update {0}",
                             L"Open Settings", L"Get logs", L"Exit", L"Instant Replay off", L"Waiting for a game",
                             L"Recording", L"{0} \u00b7 last {1}", L"{0} s", L"{0} min", L"Logs saved",
                             L"Attach the selected .zip to your report.", L"Couldn't save logs"}) {
        CAPTURE(std::wstring(s));
        CHECK(HasRussian(s));
    }
    SetUiLanguage("en");
    CHECK(TrayTooltip(true) == L"Ombra \u2014 Instant Replay on");
    {
        RussianUi ru;
        CHECK(TrayTooltip(true) == L"Ombra \u2014 мгновенный повтор включён");
        CHECK(TrayTooltip(false) == L"Ombra \u2014 мгновенный повтор выключен");
        CHECK(TrF(L"{0} \u00b7 last {1}", {Tr(L"Recording"), TrF(L"{0} s", {L"30"})}) == L"Запись \u00b7 последние 30 с");
    }
    CHECK_FALSE(UiRussian());
}

TEST_CASE("i18n: save and recording toasts read in Russian, with Russian units") {
    SaveToastInfo one;
    one.clips = 1;
    one.seconds = 30.0f;
    SetToastGame(one, L"VALORANT");
    SaveToastInfo two;
    two.clips = 2;
    two.seconds = 90.0f;
    {
        RussianUi ru;
        CHECK(SavedToastText(one).title == L"Клип сохранён");
        CHECK(SavedToastText(one).detail == L"Последние 30 с \u00b7 VALORANT");
        CHECK(SavedToastText(one).stat == L"30 с");
        CHECK(SavedToastText(two).title == L"Сохранено клипов: 2");
        CHECK(SavedToastText(two).detail == L"Последние 1 мин 30 с");
        CHECK(RecordingSavedText(0).title == L"Запись сохранена");
        CHECK(RecordingSavedText(725).detail == L"12 мин 5 с");
        CHECK(RecordingSavedText(3599.6).detail == L"1 ч");
        CHECK(RecordingSavedText(4830).detail == L"1 ч 20 мин");
        CHECK(RecordingRecoveredText(725, 1).title == L"Запись восстановлена");
        CHECK(RecordingRecoveredText(725, 3).title == L"Восстановлено записей: 3");
        const ToastText pending = PendingSaveText(30000, 5000, 1000);
        CHECK(pending.title == L"Запись клипа");
        CHECK(pending.detail == L"Осталось 25 с");
        CHECK(PendingSaveText(0, 5000, 1000).title == L"Сохранение клипа\u2026");
        const std::wstring long_name(60, L'x');
        CHECK(ToastAppNames({long_name, L"Other", L"Third"}).ends_with(L" и ещё 2"));
    }
    CHECK(SavedToastText(one).detail == L"Last 30 s \u00b7 VALORANT");
    CHECK(RecordingSavedText(725).detail == L"12 min 5 s");
}

TEST_CASE("i18n: sizes, free space and the stutter warning in Russian") {
    ombra_ui::DiskLocation disk;
    disk.drive = L"D:";
    disk.free_bytes = 512.0 * 1024 * 1024;
    disk.is_default = true;
    int tone = 0;
    {
        RussianUi ru;
        CHECK(ombra_ui::FormatMemory(1.5 * 1024 * 1024 * 1024) == L"1,50 ГБ");
        CHECK(ombra_ui::FormatMemory(512.0 * 1024 * 1024) == L"512 МБ");
        CHECK(disk.Caption() == L"Папка по умолчанию \u00b7 Свободно 512 МБ на D:");
        CHECK(ombra_ui::FrameNotice({120, 7200, 1560, 0, 60, L"game"}, &tone) ==
              L"Последние 2 мин: игра выдаёт 47 из 60 кадр/с; Ombra ничего не пропустила");
        CHECK(ombra_ui::FrameNotice({120, 7086, 40, 114, 60, L"game"}, &tone) ==
              L"Последние 2 мин: Ombra пропустила 2% кадров, клипы могут дёргаться");
    }
    CHECK(ombra_ui::FormatMemory(1.5 * 1024 * 1024 * 1024) == L"1.50 GB");
    CHECK(disk.Caption() == L"Default folder \u00b7 512 MB free on D:");
    CHECK(ombra_ui::FrameNotice({120, 7200, 1560, 0, 60, L"game"}, &tone) ==
          L"Last 2 min: the game sent 47 of 60 fps; Ombra dropped none");
}

}  // namespace ombra::test
