// The Quick Sync probe's report (qsv_probe.h): what the child writes and what the engine makes of it.
// Headless: the probe itself needs an Intel GPU (`ombra.exe qsvprobe`).

#include <doctest/doctest.h>

#include "ombra/amf_probe.h"
#include "ombra/child_process.h"
#include "ombra/encode_target.h"
#include "ombra/probe_cache.h"
#include "ombra/qsv_probe.h"

namespace ombra::test {

namespace {

// With a log line of the encoder's in between, as in a real run.
const std::string kHealthy =
    "try=device\r\ntry=runtime\r\nadapter=0000000100012235 runtime=1.35\r\ntry=h264 open\r\n"
    "[12:00:00.000] [INFO ] [E 1 2] quick sync        h264 1920x1080 @60  us=5\r\n"
    "h264=ok us=16200 off by 0.8\r\nhevc=unverified us=32800 no decoder to check it with\r\n"
    "av1=unsupported\r\ntry=runtime close\r\n";

}  // namespace

TEST_CASE("ChildStuckAfter: a step that stops moving ends early, one that keeps moving runs to the cap") {
    CHECK(ChildStuckAfter(3400, 3400, 4000, 12000) == ChildStuck::kNo);     // a slow cold start's first steps
    CHECK(ChildStuckAfter(4000, 4000, 4000, 12000) == ChildStuck::kStall);  // a step that never returns
    CHECK(ChildStuckAfter(11900, 300, 4000, 12000) == ChildStuck::kNo);     // slow, but every step moves
    CHECK(ChildStuckAfter(12000, 300, 4000, 12000) == ChildStuck::kCap);
}

TEST_CASE("FinishQsvProbe: a healthy child's report") {
    const auto r = FinishQsvProbe(kHealthy, false, 0);
    CHECK(r.ran);
    CHECK(r.error.empty());
    CHECK(r.step.empty());
    REQUIRE(r.adapters.size() == 1);
    const QsvAdapterCaps& a = r.adapters[0];
    CHECK(a.luid.LowPart == 0x12235);
    CHECK(a.luid.HighPart == 1);
    CHECK(a.runtime == "1.35");
    CHECK(a.h264.state == QsvCodecState::kOk);
    CHECK(a.h264.Usable());
    CHECK(a.h264.balanced_us == 16200);
    CHECK(a.h264.detail == "off by 0.8");
    CHECK(a.hevc.state == QsvCodecState::kUnverified);
    CHECK(a.hevc.Usable());
    CHECK(a.hevc.balanced_us == 32800);
    CHECK(a.av1.state == QsvCodecState::kUnsupported);
    CHECK_FALSE(a.av1.Usable());
    CHECK(a.av1.balanced_us == 0);
}

TEST_CASE("FinishQsvProbe: a codec that failed leaves the others, and each GPU its own") {
    const auto r = FinishQsvProbe(
        "adapter=0000000000000001 runtime=1.35\nh264=ok us=16200\nhevc=failed us=9000 wrong picture, off by 41.0\n"
        "adapter=0000000000000002\nh264=unsupported no Quick Sync runtime in the driver\n",
        false, 0);
    REQUIRE(r.adapters.size() == 2);
    CHECK(r.adapters[0].h264.Usable());
    CHECK_FALSE(r.adapters[0].hevc.Usable());
    CHECK(r.adapters[0].hevc.detail == "wrong picture, off by 41.0");
    CHECK(r.adapters[0].av1.state == QsvCodecState::kUntested);
    CHECK_FALSE(r.adapters[0].av1.Usable());
    CHECK(r.adapters[1].runtime.empty());
    CHECK_FALSE(r.adapters[1].h264.Usable());
    CHECK(r.adapters[1].h264.detail == "no Quick Sync runtime in the driver");
}

TEST_CASE("FinishQsvProbe: a child that hung or died leaves no GPU usable and says where") {
    const std::string cut = kHealthy.substr(0, kHealthy.find("hevc=")) + "try=hevc encode\n";

    const auto own_deadline = FinishQsvProbe(cut + "error=timed out\n", false, 1);
    CHECK(own_deadline.adapters.empty());
    CHECK(own_deadline.error == "timed out");
    CHECK(own_deadline.step == "hevc encode");

    const auto killed = FinishQsvProbe(cut, true, 1);
    CHECK(killed.adapters.empty());
    CHECK(killed.error == "probe process hung");
    CHECK(killed.step == "hevc encode");

    const auto crashed = FinishQsvProbe(kHealthy, false, 0xC0000005);  // in the driver's teardown
    CHECK(crashed.adapters.empty());
    CHECK(crashed.error == "probe process died (exit 0xC0000005)");
    CHECK(crashed.step == "runtime close");

    CHECK_FALSE(FinishQsvProbe("", false, 0).error.empty());
}

TEST_CASE("QsvProbeFailures: a hang, a crash or a failed self-test is reported, a missing codec isn't") {
    CHECK(QsvProbeFailures({}).empty());  // no Intel GPU
    CHECK(QsvProbeFailures(FinishQsvProbe(kHealthy, false, 0)).empty());

    const std::string cut = kHealthy.substr(0, kHealthy.find("hevc=")) + "try=hevc encode\n";
    const auto hung = QsvProbeFailures(FinishQsvProbe(cut, true, 1));
    REQUIRE(hung.size() == 1);
    CHECK(hung[0].code == "qsv_probe_hung:hevc_encode");
    CHECK(QsvProbeFailures(FinishQsvProbe(cut + "error=timed out\n", false, 1))[0].code == "qsv_probe_hung:hevc_encode");
    // The child's progress lines say when the step began, how far it got and which deadline ended it.
    const auto stalled = QsvProbeFailures(FinishQsvProbe(
        cut + "step_ms=3412\nframes=1\nframes=2\ntimeout=stall\nerror=timed out\n", false, 1));
    REQUIRE(stalled.size() == 1);
    CHECK(stalled[0].code == "qsv_probe_hung:hevc_encode");
    const auto has = [&](const char* key, const char* value) {
        for (const auto& [k, v] : stalled[0].context)
            if (k == key) return v == value;
        return false;
    };
    CHECK(has("step_started_ms", "3412"));
    CHECK(has("frames_done", "2"));
    CHECK(has("timeout", "stall"));
    // A later step starts its count again.
    const auto next = FinishQsvProbe(cut + "step_ms=10\nframes=6\ntry=hevc close\nerror=timed out\n", false, 1);
    CHECK(next.step == "hevc close");
    CHECK(next.step_started_ms == -1);
    CHECK(next.frames_done == 0);
    const auto died = QsvProbeFailures(FinishQsvProbe(kHealthy, false, 0xC0000005));
    REQUIRE(died.size() == 1);
    CHECK(died[0].code == "qsv_probe_died:runtime_close");  // the exit code stays out of the fingerprint
    CHECK(died[0].context[0].second == "probe process died (exit 0xC0000005)");
    CHECK(QsvProbeFailures(FinishQsvProbe("", false, 0))[0].code == "qsv_probe_no_gpu");
    CHECK(QsvProbeFailures(FinishQsvProbe("error=no Intel GPU\n", false, 0))[0].code == "qsv_probe_no_gpu");
    CHECK(QsvProbeFailures(FinishQsvProbe("error=CreateDXGIFactory1 failed\n", false, 0))[0].code ==
          "qsv_probe_error:start");
    QsvProbeResult launch;
    launch.ran   = true;
    launch.fault = QsvProbeFault::kLaunch;
    launch.error = "CreateProcess failed";
    CHECK(QsvProbeFailures(launch)[0].code == "qsv_probe_launch");

    const auto codecs = QsvProbeFailures(FinishQsvProbe(
        "adapter=0000000000000001 runtime=1.35\nh264=ok us=16200\nhevc=failed us=9000 wrong picture, off by 41.0\n"
        "av1=unsupported\nadapter=0000000000000002\nh264=unsupported no Quick Sync runtime in the driver\n",
        false, 0));
    REQUIRE(codecs.size() == 1);
    CHECK(codecs[0].code == "qsv_probe_failed:hevc");
    CHECK(codecs[0].context[0].second == "wrong picture, off by 41.0");
}

TEST_CASE("FormatQsvCodec: what the child writes reads back the same") {
    for (const QsvCodecCaps& caps : {QsvCodecCaps{QsvCodecState::kOk, 16200, "off by 0.8"},
                                     QsvCodecCaps{QsvCodecState::kUnverified, 1, ""},
                                     QsvCodecCaps{QsvCodecState::kOk, 21000, "off by 1.2", 1920, 1088},
                                     QsvCodecCaps{QsvCodecState::kOk, 0, "", 1920, 1088},
                                     QsvCodecCaps{QsvCodecState::kUnsupported, 0, ""},
                                     QsvCodecCaps{QsvCodecState::kFailed, 0, "MFXVideoENCODE_Init:-3"}}) {
        for (const VideoCodec codec : {VideoCodec::H264, VideoCodec::HEVC, VideoCodec::AV1}) {
            const auto r = ParseQsvProbeOutput("adapter=1\n" + FormatQsvCodec(codec, caps) + "\n");
            REQUIRE(r.adapters.size() == 1);
            CHECK(r.adapters[0].For(codec).state == caps.state);
            CHECK(r.adapters[0].For(codec).balanced_us == caps.balanced_us);
            CHECK(r.adapters[0].For(codec).detail == caps.detail);
            CHECK(r.adapters[0].For(codec).coded_w == caps.coded_w);
            CHECK(r.adapters[0].For(codec).coded_h == caps.coded_h);
        }
    }
}

TEST_CASE("ParseQsvProbeOutput: AV1 that came back padded gives the adapter a 16x16 AV1 alignment") {
    auto r = ParseQsvProbeOutput("adapter=1\nh264=ok us=11000\nav1=ok us=9000 coded=1920x1088 off by 0.4\n");
    REQUIRE(r.adapters.size() == 1);
    CHECK(r.adapters[0].av1_align_w == 16);
    CHECK(r.adapters[0].av1_align_h == 16);
    CHECK(r.adapters[0].av1.detail == "off by 0.4");
    r = ParseQsvProbeOutput("adapter=1\nh264=ok\nav1=ok us=9000\n");
    REQUIRE(r.adapters.size() == 1);
    CHECK(r.adapters[0].av1_align_w == 1);
    CHECK(r.adapters[0].av1_align_h == 1);
}

TEST_CASE("Kept probes: a pass comes back whole under today's LUID, for this build and driver only") {
    const LUID       boot1{0x12235, 0}, boot2{0x0dd5a, 0};
    const ProbeGpu   uhd1{boot1, "8086:9bc4:00000000:05 31.0.101.2140"};
    const ProbeGpu   uhd2{boot2, uhd1.id};  // the same GPU after a reboot
    const std::string fresh =
        "adapter=0000000000012235 runtime=1.35\nh264=ok us=16200 off by 0.8\nhevc=failed us=9000 wrong picture, off by 41.0\n"
        "av1=ok us=9000 coded=1920x1088 off by 0.4\n";
    const QsvProbeResult ran = FinishQsvProbe(fresh, false, 0);
    REQUIRE(ran.adapters.size() == 1);

    const auto kept = ParseKeptProbes(FormatKeptProbes(
        KeepProbePasses({}, "qsv", "0.3.1+abc", {uhd1}, {{boot1, FormatQsvAdapter(ran.adapters[0])}})));
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].lines[0] == "adapter=* runtime=1.35");

    const auto report = KeptProbeReport(kept, "qsv", "0.3.1+abc", {uhd2});
    REQUIRE(report);
    QsvProbeResult back = FinishQsvProbe(*report, false, 0);
    back.kept           = true;
    REQUIRE(back.adapters.size() == 1);
    const QsvAdapterCaps& a = back.adapters[0];
    CHECK(SameLuid(a.luid, boot2));
    CHECK(a.runtime == "1.35");
    CHECK(a.h264.balanced_us == 16200);
    CHECK(a.hevc.state == QsvCodecState::kFailed);
    CHECK(a.av1.coded_h == 1088);
    CHECK(a.av1_align_w == 16);
    CHECK(QsvProbeFailures(back).empty());  // reported when it ran

    CHECK_FALSE(KeptProbeReport(kept, "qsv", "0.3.2+def", {uhd2}));  // another build
    CHECK_FALSE(KeptProbeReport(kept, "amf", "0.3.1+abc", {uhd2}));
    CHECK_FALSE(KeptProbeReport(kept, "qsv", "0.3.1+abc", {{boot2, "8086:9bc4:00000000:05 31.0.101.5000"}}));  // new driver
    CHECK_FALSE(KeptProbeReport(kept, "qsv", "0.3.1+abc", {uhd2, {{7, 0}, "8086:46a6:00000000:0c 31.0.101.5000"}}));
    CHECK_FALSE(KeptProbeReport(kept, "qsv", "0.3.1+abc", {}));
    CHECK_FALSE(KeptProbeReport(kept, "qsv", "0.3.1+abc", {{boot2, ""}}));  // driver version unknown
    CHECK(KeepProbePasses({}, "qsv", "b", {{boot1, ""}}, {{boot1, {"adapter=1 runtime=1.35"}}}).empty());
    // Two GPUs that look the same: which kept answer is whose is unknown.
    CHECK_FALSE(KeptProbeReport(kept, "qsv", "0.3.1+abc", {uhd2, {{7, 0}, uhd1.id}}));
    CHECK(KeepProbePasses({}, "qsv", "b", {uhd1, {{7, 0}, uhd1.id}}, {{boot1, {"adapter=1 runtime=1.35"}}}).empty());
}

TEST_CASE("Kept probes: a failed run drops the GPU's pass, a new build drops them all, others stay") {
    const ProbeGpu intel{{1, 0}, "8086:9bc4:00000000:05 31.0.101.2140"};
    const ProbeGpu amd{{2, 0}, "1002:15bf:00000000:c1 32.0.12011.1036"};
    std::vector<KeptProbe> kept = KeepProbePasses({}, "qsv", "b1", {intel}, {{intel.luid, {"adapter=1 runtime=1.35", "h264=ok"}}});
    kept = KeepProbePasses(kept, "amf", "b1", {amd}, {{amd.luid, FormatAmfAdapter({amd.luid, true, true, true, 64, 16}, "1.5.2")}});
    REQUIRE(kept.size() == 2);

    const auto amf = KeptProbeReport(kept, "amf", "b1", {amd});
    REQUIRE(amf);
    const AmfProbeResult a = FinishAmfProbe(*amf, false, 0);
    CHECK(a.error.empty());
    CHECK(a.runtime_version == "1.5.2");
    REQUIRE(a.adapters.size() == 1);
    CHECK(SameLuid(a.adapters[0].luid, amd.luid));
    CHECK(a.adapters[0].av1_align_w == 64);

    const auto failed = KeepProbePasses(kept, "qsv", "b1", {intel}, {});
    REQUIRE(failed.size() == 1);
    CHECK(failed[0].probe == "amf");
    CHECK(KeepProbePasses(kept, "qsv", "b2", {intel}, {}).empty());
    // Lines that would break the file aren't kept.
    CHECK(KeepProbePasses({}, "qsv", "b1", {intel}, {{intel.luid, {"adapter=1", "h264=ok\tx"}}}).empty());
    // A damaged file reads as what it still holds.
    CHECK(ParseKeptProbes("garbage\nqsv\tb1\n\tb1\tid\tline\nqsv\tb1\tid\tadapter=*\n").size() == 1);
}

}  // namespace ombra::test
