# Contributing to Ombra

Thanks for helping. Bug reports and suggestions go in [issues](../../issues/new/choose), each with a
short form. For code, open an issue first for anything bigger than a small fix, so we can agree on
the shape before you spend time on it.

## Building

Needs Windows 11, Visual Studio Build Tools (MSVC and the Windows SDK), CMake and Ninja.

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1   # -> build\Release
build\Release\ombra-tests.exe                        # headless tests, about 20 s (needs ffmpeg on PATH)
build\Release\ombra-tests.exe --gpu                  # adds the encoders and real capture
```

`build.ps1` downloads a pinned, hash-checked nasm for x264. Tests run in an isolated home under
`%TEMP%\ombra-tests\` and never touch your own config, clips or running Ombra.

## How the code is laid out

- `ombra.exe` (`src/ombra/`) is the engine: capture, encoders, the replay buffer, audio, saving, the
  tray and hotkeys. It runs all the time, so it stays small and cheap.
- `ombra-ui.exe` (`src/ombra-ui/`) is the Alt+Z overlay. It starts when opened, closes when hidden,
  and talks to the engine over a named pipe.
- `tests/` holds the doctest suite. New tests go there.

## Rules that keep Ombra working

- **Nothing touches the game process.** Capture is Windows Graphics Capture only: no hooks, no
  injected DLLs. Anti-cheat compatibility depends on it.
- **Windows 11 only.** Check capabilities at runtime; no Windows 10 code paths.
- **Small and cheap.** The engine runs all the time. Say what a change costs in memory and CPU.
- **UI changes need screenshots.** `ombra-ui.exe --drive SCRIPT` renders the overlay headlessly,
  without an engine, to PNGs; attach before and after to the pull request. The command list is at
  the top of `src/ombra-ui/driver.cpp`.
- Copied or ported code keeps a header comment naming its source and licence, and gets an entry in
  `THIRD-PARTY-NOTICES.txt`.
- **Text the user reads goes through `Tr`** (`src/ombra/i18n.h`): `Tr(L"Clip saved")`, `TrF` for
  `{0}` placeholders, `TrNF` for counts, `TrC` when the same English means two things. Write whole
  sentences with placeholders, never English glued from parts. After changing such text, run
  `py -I scripts/i18n.py extract` and commit `lang/ombra.pot`. CI runs `check`. The CLI, logs and
  the pipe API stay English. Text kept in a table or a variable needs `N_(L"...")` where it is
  written, or the extractor misses it: `py -I scripts/i18n.py pseudo <dir>` writes a pseudo-locale
  of only the template's strings, and with `OMBRA_LANG_DIR=<dir> OMBRA_UI_LANG=qps-ploc` any plain
  English left on screen (`--drive`'s `text`) is a string the template lacks.

## Translating

A translation is one gettext file, `lang/<code>.po`; any string it lacks shows in English.

1. `py -I scripts/i18n.py update <code>` creates or refreshes the file from `lang/ombra.pot`. The
   language needs a plural rule in `kLanguages` (`src/ombra/i18n.cpp`); ask in an issue if yours
   is missing. A new file also needs its line in `src/ombra-ui/lang.rc`; the script prints it.
2. Translate with [Poedit](https://poedit.net) or any text editor. Keep `{0}`, `{1}`... (their
   order may change). A plural entry needs every form.
3. Preview it without building: run Ombra with `OMBRA_LANG_DIR` set to your `lang` folder and
   `OMBRA_UI_LANG=<code>`. `OMBRA_UI_LANG=qps-ploc` shows the pseudo-locale, which marks every
   translatable string and lengthens it by a third, so text that isn't translatable or gets cut
   off stands out. With a build, `py -I scripts/check-translation.py <code>` renders the Settings
   pages, Home and setup to PNGs and lists text that overflows or is cut.
4. `py -I scripts/i18n.py check` must pass. Open a pull request with only the `.po` file (and the
   `lang.rc` line for a new language), with `--drive` screenshots of a few screens.

## Licence

Ombra is GPL-3.0-or-later. By contributing you agree your contribution is released under the same
licence.
