// What is hurting clips right now, for get_status.conditions: kinds and numbers only. The UI
// words each kind; the engine decides when one applies, so every client reads the same verdict.
#pragma once

namespace ombra {

// A save's frames right now (get_status.frames): stored, of them repeated, and dropped.
struct FrameCounts {
    double seconds = 0, frames = 0, repeated = 0, dropped = 0;
};

enum class ConditionSeverity { Warning, Danger };

// The one frame condition, or None. Drops win over a slow source: they're Ombra's own, and two
// entries for one stutter would count twice.
struct FrameCondition {
    enum class Kind { None, FramesDropped, SourceFps, PresetSlow } kind = Kind::None;
    ConditionSeverity severity = ConditionSeverity::Warning;
    double seconds = 0;      // the span judged
    double dropped_pct = 0;  // FramesDropped, PresetSlow
    double sent_fps = 0;     // SourceFps: new frames per second
    double fps = 0;          // SourceFps: the output rate
    int    preset = 0;       // PresetSlow: the explicit preset (PresetIndex) that can't keep up
};

// `fps` is the output rate. `judge_source`: the source is a running game, whose repeated frames
// mean it rendered below the output rate. A display or a window repeats frames whenever it stands
// still, and its clip doesn't stutter for it.
inline FrameCondition JudgeFrames(const FrameCounts& in, double fps, bool judge_source) {
    FrameCondition out;
    // Too little footage to say anything: the first seconds after a start or a rebuild.
    if (in.seconds < 10 || in.frames <= 0) return out;
    out.seconds = in.seconds;
    // Thresholds as OBS's stats dock colours skipped frames: over 1% a warning, over 5% an error.
    const double dropped_pct = in.dropped * 100.0 / (in.frames + in.dropped);
    if (dropped_pct > 1.0) {
        out.kind = FrameCondition::Kind::FramesDropped;
        out.severity = dropped_pct > 5.0 ? ConditionSeverity::Danger : ConditionSeverity::Warning;
        out.dropped_pct = dropped_pct;
        return out;
    }
    if (!judge_source || fps <= 0) return FrameCondition{};
    const double sent = (in.frames - in.repeated) / in.seconds;
    if (sent >= fps * 0.9) return FrameCondition{};
    out.kind = FrameCondition::Kind::SourceFps;
    out.sent_fps = sent;
    out.fps = fps;
    out.dropped_pct = dropped_pct;  // under 1%: "dropped none" only when it is 0
    return out;
}

// `frames` (JudgeFrames') once an explicit preset `preset` can't keep up (the supervisor's verdict,
// auto_preset.h): the slow preset replaces it, whatever it was. It is the cause with a fix ("Use
// Auto"), and one stutter must not make two entries. It stands with no drops yet too: encodes near the
// frame period are one hitch from dropping. Auto, or p1, has nothing faster, so it never gets here.
inline FrameCondition WithSlowPreset(const FrameCondition& frames, const FrameCounts& in, int preset) {
    FrameCondition out;
    out.kind = FrameCondition::Kind::PresetSlow;
    out.preset = preset;
    out.seconds = in.seconds;
    out.dropped_pct = in.frames > 0 ? in.dropped * 100.0 / (in.frames + in.dropped) : 0;
    out.severity = frames.kind == FrameCondition::Kind::FramesDropped ? frames.severity : ConditionSeverity::Warning;
    return out;
}

}  // namespace ombra
