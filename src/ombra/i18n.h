// The UI's language: English as written in the source, Russian from a table of translations.
//
// Every user-facing string goes through Tr() at the point it is shown, keyed by its English text,
// so a missing translation shows the English one rather than nothing. Strings built from parts use
// TrF() with {0}, {1}... in the English template, so a translation can reorder them.
//
// The language is set once per process from ui.language: the overlay and a toast read it at
// start (each is its own short-lived process), the engine's tray on every menu open. Not
// thread-safe to change while another thread reads it; nothing does.
#pragma once

#include <initializer_list>
#include <string>

namespace ombra {

// "auto" | "en" | "ru". auto: Windows' display language (Russian -> ru, anything else -> en).
// OMBRA_UI_LANG in the environment overrides the setting (tests, ombra-ui --drive).
void SetUiLanguage(const std::string& setting);
bool UiRussian();

// `en` in the current language: its translation when there is one, else `en` itself.
const wchar_t* Tr(const wchar_t* en);
std::wstring   Tr(const std::wstring& en);
// The translated template with {0}, {1}... replaced by `args`.
std::wstring TrF(const wchar_t* en, std::initializer_list<std::wstring> args);

// Test seam: how many entries the Russian table has, and whether `en` is one of them.
size_t RussianEntryCount();
bool   HasRussian(const wchar_t* en);

}  // namespace ombra
