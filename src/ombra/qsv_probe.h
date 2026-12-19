// Does Intel Quick Sync work on this machine, for which codecs, and how fast? Asked in a child process
// (`ombra.exe qsvprobe`), as for AMF (amf_probe.h): opening the runtime loads driver code, which can
// hang or crash. The child runs the real QsvEncoder on known frames, decodes what it wrote and compares.
#pragma once

#include "ombra/video_codec.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ombra {

enum class QsvCodecState {
    kUntested,
    kOk,
    kUnverified,   // encodes, but the GPU has no decoder to check the result with
    kUnsupported,  // the GPU or its runtime doesn't have it
    kFailed,       // it should work and doesn't
};

struct QsvCodecCaps {
    QsvCodecState state       = QsvCodecState::kUntested;
    uint32_t      balanced_us = 0;  // what one 1080p frame takes at TargetUsage 4, 0 when unknown
    std::string   detail;           // the failing step and status, or a remark
    // The size the bitstream codes the probe's 1920x1080 at, when it differs (AV1 may pad). 0 otherwise.
    uint32_t      coded_w = 0, coded_h = 0;

    bool Usable() const { return state == QsvCodecState::kOk || state == QsvCodecState::kUnverified; }
};

struct QsvAdapterCaps {
    LUID         luid{};
    std::string  runtime;  // its API version, "1.35" (Media SDK) or "2.9" (VPL)
    QsvCodecCaps h264, hevc, av1;
    // AV1 codes exactly only at multiples of this (PlanEncode): 16x16 when the probe saw 1920x1080 come
    // out padded (QsvEncoder aligns its frames to 16), else 1x1.
    uint32_t     av1_align_w = 1, av1_align_h = 1;

    const QsvCodecCaps& For(VideoCodec codec) const {
        return codec == VideoCodec::AV1 ? av1 : codec == VideoCodec::HEVC ? hevc : h264;
    }
    QsvCodecCaps& For(VideoCodec codec) {
        return codec == VideoCodec::AV1 ? av1 : codec == VideoCodec::HEVC ? hevc : h264;
    }
};

// What went wrong with the child itself, when `error` is set.
enum class QsvProbeFault {
    kNone,
    kLaunch,  // it couldn't be started
    kHung,    // past its own deadline or the parent's
    kDied,    // a non-zero exit: a crash
    kNoGpu,   // it found no Intel GPU where the parent saw one
    kChild,   // it reported another error
};

struct QsvProbeResult {
    bool                        ran = false;  // false: no Intel GPU
    std::vector<QsvAdapterCaps> adapters;
    QsvProbeFault               fault = QsvProbeFault::kNone;
    std::string                 error;  // why no adapter counts: the child hung, died or couldn't start
    std::string                 step;   // what the child was doing then ("hevc encode")
    long                        step_started_ms = -1;  // when that step began, in ms since the child started
    uint32_t                    frames_done     = 0;   // frames that step had finished
    std::string                 timeout;               // the child's own deadline that ended it: "stall" or "cap"
    DWORD                       elapsed_ms = 0;
    bool                        kept = false;  // an earlier start's pass (probe_cache.h); the child didn't run
};

// Parent side: skips cheaply when there's no Intel GPU, otherwise answers from a kept pass when
// `use_kept` (probe_cache.h) or runs the child with a hard timeout. Never dies. Logs the result.
QsvProbeResult ProbeQsvOutOfProcess(bool use_kept);
// The child's lines for one adapter's answer, as FinishQsvProbe reads them back.
std::vector<std::string> FormatQsvAdapter(const QsvAdapterCaps& caps);

// Child side (`ombra.exe qsvprobe`): writes "key=value" lines to stdout and exits. Must run before
// Log::Init and the instance lock. Also a command to run by hand: `ombra.exe qsvprobe | more`.
int RunQsvProbeChild();

// Pure, for headless tests.
std::string    FormatQsvCodec(VideoCodec codec, const QsvCodecCaps& caps);  // the child's line for a codec
QsvProbeResult ParseQsvProbeOutput(const std::string& text);
// The child's report, trusted only if it ran to a clean exit: otherwise `error` says why and no
// adapter counts.
QsvProbeResult FinishQsvProbe(const std::string& output, bool timed_out, unsigned long exit_code);
// One line per adapter for people, or why there is none.
std::vector<std::string> DescribeQsvProbe(const QsvProbeResult& result);

// An error report for each way the probe failed: the child hung, died or couldn't run, or a codec
// failed its self-test. Not a codec the driver lacks. `code` is a stable token (crash_upload.h
// ReportError); status numbers and the child's own words go in `context`.
struct QsvProbeFailure {
    std::string                                      code;
    std::string                                      detail;
    std::vector<std::pair<std::string, std::string>> context;
};
std::vector<QsvProbeFailure> QsvProbeFailures(const QsvProbeResult& result);

}  // namespace ombra
