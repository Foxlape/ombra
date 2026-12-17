// encode.preset "auto": when to move the encoder to a faster preset. A pure judgement over windowed
// pacer counters, so the watchdog owns no policy and tests need no encoder.
#pragma once

#include "ombra/latency.h"

#include <cstdint>

namespace ombra {

// The encoder is overloaded when the slowest few percent of encodes use most of one frame period:
// the pacer encodes synchronously, so a tick that runs past its period is a late or dropped frame.
constexpr double kPresetBudgetShare = 0.8;
constexpr double kPresetSlowQuantile = 0.95;
// Footage a verdict needs: fewer ticks (a static screen, a start) says nothing.
constexpr double kPresetWindowSeconds = 6.0;

// Whether `window` (counters since the last reset) shows an encoder that can't keep up at `fps`.
// Frames the pacer repeated (duplicates) carry no encode, so they are not counted.
inline bool EncoderOverBudget(const TickCounters& window, double fps) {
    if (fps <= 0) return false;
    const uint64_t encoded = window.encode.Total();
    if (encoded < static_cast<uint64_t>(fps * kPresetWindowSeconds * 0.5)) return false;
    return window.encode.Percentile(kPresetSlowQuantile) > 1000.0 / fps * kPresetBudgetShare;
}

// Auto only speeds up, after two over-budget windows in a row (the supervisor's); a slower preset
// would be tried against the same load that forced the step. The stepped preset holds across encoder
// rebuilds until encode.preset changes.
constexpr int kPresetOverWindows  = 2;
// Clean windows in a row that clear an overloaded verdict: a load near the line must not make the
// status condition come and go every window.
constexpr int kPresetClearWindows = 5;

// The overloaded verdict after a window. `stuck`: nothing faster is in reach (an explicit preset, or
// Auto at p1) and the encoder runs the preset asked for. Streaks count windows in a row.
inline bool PresetOverloadedAfter(bool was, int over_streak, int clean_streak, bool stuck) {
    if (!stuck) return false;
    if (over_streak >= kPresetOverWindows) return true;
    return was && clean_streak < kPresetClearWindows;
}

}  // namespace ombra
