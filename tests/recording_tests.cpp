// Recording (recording.h) without a GPU: the ring's continuing reader, the streaming MP4 writer, and
// the Recorder end to end on a real-time feed of the H.264 fixture and a tone, judged by ffprobe.

#include <doctest/doctest.h>

#include "support/audio_analysis.h"
#include "support/h264_fixture.h"
#include "support/media_probe.h"
#include "support/process.h"
#include "support/test_env.h"

#include "ombra/audio_tracks.h"
#include "ombra/clip_file.h"
#include "ombra/mux.h"
#include "ombra/recording.h"
#include "ombra/reconfig.h"
#include "ombra/ring.h"
#include "ombra/util.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <algorithm>
#include <functional>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

namespace ombra::test {

namespace {

// A ring of tiny synthetic AUs: tick t at qpc 1000 + t, a keyframe every `gop`.
void FeedSynthetic(Ring& ring, uint64_t first, uint64_t count, uint64_t gop = 10) {
    const uint8_t byte = 0;
    for (uint64_t t = first; t < first + count; ++t)
        ring.Append(&byte, 1, static_cast<int64_t>(1000 + t), t, t % gop == 0);
}

std::shared_ptr<SegmentParams> FixtureParams(uint32_t width_override = 0) {
    const H264Fixture& fx = StandardFixture();
    auto p          = std::make_shared<SegmentParams>();
    p->codec_header = fx.sps_pps;
    p->width        = width_override ? width_override : fx.width;
    p->height       = fx.height;
    p->fps          = fx.fps;
    return p;
}

std::string Utf8(const std::wstring& w) { return NarrowUtf8(w); }

}  // namespace

TEST_CASE("ring: PinAfter continues mid-GOP from where the reader stopped") {
    Ring ring;
    ring.Init(1u << 20, 1u << 16);
    FeedSynthetic(ring, 0, 25);

    RingContinuation c;
    RingPin pin = ring.PinAfter(1000 + 12, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK_FALSE(c.gap);
    CHECK(c.next_barrier_qpc == (std::numeric_limits<int64_t>::max)());
    REQUIRE(pin.size() == 12);  // ticks 13..24, starting on a non-keyframe
    CHECK(pin.front().index == 13);
    CHECK_FALSE(pin.front().is_keyframe);
    CHECK(pin.back().index == 24);

    // max_qpc is exclusive.
    RingPin capped = ring.PinAfter(1000 + 12, 1000 + 15, &c);
    REQUIRE(capped.size() == 2);
    CHECK(capped.back().index == 14);

    // Nothing new: empty, no gap.
    RingPin none = ring.PinAfter(1000 + 24, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK(none.empty());
    CHECK_FALSE(c.gap);
}

TEST_CASE("ring: PinAfter reports a gap once unread footage was evicted or the ring re-Inited") {
    Ring ring;
    ring.Init(40, 8);  // 1-byte AUs: holds ~40 ticks
    FeedSynthetic(ring, 0, 20);
    RingContinuation c;
    ring.PinAfter(1000 + 5, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK_FALSE(c.gap);

    FeedSynthetic(ring, 20, 60);  // evicts the front, past tick 5
    RingPin pin = ring.PinAfter(1000 + 5, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK(c.gap);
    CHECK(pin.empty());
    // A reader that already has everything evicted is fine.
    ring.PinAfter(1000 + 79, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK_FALSE(c.gap);

    ring.Init(1u << 20, 1u << 16);  // a buffer-size change: everything held is gone
    FeedSynthetic(ring, 80, 5);
    ring.PinAfter(1000 + 70, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK(c.gap);  // ticks 71..79 went with the old arena
    ring.PinAfter(1000 + 79, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK_FALSE(c.gap);  // a reader that had read everything the old arena held
    ring.PinAfter(1000 + 81, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK_FALSE(c.gap);  // a reader that started after the re-Init
}

TEST_CASE("ring: PinAfter stops before the next barrier and names it") {
    Ring ring;
    ring.Init(1u << 20, 1u << 16);
    FeedSynthetic(ring, 0, 20);
    auto params = std::make_shared<SegmentParams>();
    params->width = 1234;
    ring.Barrier(1000 + 20, params);
    FeedSynthetic(ring, 20, 15);

    RingContinuation c;
    RingPin pin = ring.PinAfter(1000 + 4, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK(c.next_barrier_qpc == 1000 + 20);
    REQUIRE_FALSE(pin.empty());
    CHECK(pin.back().index == 19);

    // Past the barrier: the new segment's params, no barrier ahead.
    RingPin after = ring.PinAfter(1000 + 22, (std::numeric_limits<int64_t>::max)(), &c);
    CHECK(c.next_barrier_qpc == (std::numeric_limits<int64_t>::max)());
    REQUIRE(after.Params());
    CHECK(after.Params()->width == 1234);
}

TEST_CASE("mux: Mp4StreamWriter writes a playable interleaved file in many chunks") {
    const H264Fixture& fx = StandardFixture();
    const std::wstring file = TestOutputPath(L"recording\\stream_writer.mp4");
    std::filesystem::create_directories(std::filesystem::path(file).parent_path());

    // A real AAC track: the hub's silent frame is a valid AAC-LC frame.
    AudioTrackHub hub(QpcNow(), QpcFrequency(), 192, AudioTrackHub::SizeFor(10.0, 192, 0));
    hub.SetSources({{"Desktop", "desktop"}});
    const AudioTrackHub::SlotBatch probe = hub.CollectSlots(0, QpcNow(), false);
    REQUIRE_FALSE(probe.silent_frame.empty());

    Mp4StreamWriter w;
    Mp4StreamWriter::AudioTrackSpec spec;
    spec.name        = "Desktop";
    spec.asc         = probe.asc;
    spec.bitrate_bps = probe.bitrate_bps;
    REQUIRE(w.Open(file, fx.sps_pps, fx.width, fx.height, fx.fps, VideoCodec::H264, {}, {spec}));
    // 240 frames in 8 batches of 30 (half a second each), each followed by its half second of audio.
    size_t audio_frames = 0;
    for (uint64_t t = 0; t < 240; ++t) {
        const auto& au = fx.aus[t % fx.aus.size()];
        REQUIRE(w.WriteVideo(au.annexb, au.idr, t));
        if (t % 30 == 29) {
            const size_t want = static_cast<size_t>((t + 1) * 48000 / fx.fps / 1024);
            for (; audio_frames < want; ++audio_frames) REQUIRE(w.WriteAudio(0, probe.silent_frame));
            REQUIRE(w.Flush());
        }
    }
    CHECK(w.VideoSamples() == 240);
    REQUIRE(w.Finish());

    const ProbeInfo info = Probe(file);
    REQUIRE_MESSAGE(info.ok, info.error);
    REQUIRE(info.Of("video").size() == 1);
    REQUIRE(info.Of("audio").size() == 1);
    CHECK(info.Of("audio")[0].title == "Desktop");
    CHECK(info.duration_s == doctest::Approx(4.0).epsilon(0.03));
    const VideoFrames frames = ProbeVideoFrames(file);
    CHECK(frames.count == 240);
    CHECK(frames.first_is_key);
    const std::string errors = DecodeErrors(file);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
}

TEST_CASE("mux: an Mp4StreamWriter that never got video leaves no file") {
    const H264Fixture& fx = StandardFixture();
    const std::wstring file = TestOutputPath(L"recording\\empty.mp4");
    std::filesystem::create_directories(std::filesystem::path(file).parent_path());
    {
        Mp4StreamWriter w;
        REQUIRE(w.Open(file, fx.sps_pps, fx.width, fx.height, fx.fps, VideoCodec::H264, {}, {}));
        CHECK(GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES);
        CHECK_FALSE(w.Finish());
    }
    CHECK(GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES);
}

namespace {

// The engine's rings fed in real time, as the pacer and WASAPI would: the fixture at 60 fps and a
// 440 Hz tone, both stamped with QpcNow().
class LiveRig {
public:
    explicit LiveRig(const std::wstring& folder) {
        const H264Fixture& fx = StandardFixture();
        ring.Init(32u << 20, 8u << 20);
        ring.SetBaseSegmentParams(FixtureParams());
        hub = std::make_unique<AudioTrackHub>(QpcNow(), QpcFrequency(), 192, AudioTrackHub::SizeFor(10.0, 192, 0));
        hub->SetSources({{"Desktop", "desktop"}});

        out_dir = TestOutputPath(L"recording\\" + folder);
        std::filesystem::remove_all(out_dir);
        std::filesystem::create_directories(out_dir);
        ctx.ring            = &ring;
        ctx.audio           = hub.get();
        ctx.fps             = fx.fps;
        ctx.output_root     = Utf8(out_dir);
        ctx.output_filename = "rec";
    }
    ~LiveRig() { StopFeed(); }

    void StartFeed() {
        running = true;
        feeder = std::thread([this] {
            const H264Fixture& fx = StandardFixture();
            const int64_t freq = QpcFrequency();
            const int64_t start = QpcNow();
            uint64_t tick = 0;
            int64_t audio_frame = 0;
            std::vector<int16_t> packet(480 * 2);
            while (running) {
                const int64_t now = QpcNow();
                // Video: every tick due by now.
                for (; start + static_cast<int64_t>(tick) * freq / fx.fps <= now; ++tick) {
                    // A barrier the test asked for lands on the next keyframe.
                    const auto& au = fx.aus[tick % fx.aus.size()];
                    const int64_t qpc = start + static_cast<int64_t>(tick) * freq / fx.fps;
                    if (au.idr && barrier_requested) {
                        // A new generation: its barrier at its first frame, its own tick count.
                        std::lock_guard<std::mutex> lock(barrier_mutex);
                        ring.Barrier(qpc, barrier_params);
                        tick_offset += next_tick_offset;
                        barrier_requested = false;
                        barriers_dropped++;
                    }
                    ring.Append(au.annexb.data(), au.annexb.size(), qpc, tick + tick_offset, au.idr);
                }
                // Audio: 10 ms packets up to now.
                const int64_t due = (now - start) * 48000 / freq;
                for (; audio_frame + 480 <= due; audio_frame += 480) {
                    for (size_t i = 0; i < 480; ++i) {
                        const double ph = 2.0 * std::numbers::pi * 440.0 * double(audio_frame + int64_t(i)) / 48000.0;
                        packet[i * 2] = packet[i * 2 + 1] = static_cast<int16_t>(std::lround(0.5 * 32767.0 * std::sin(ph)));
                    }
                    hub->Append(0, packet.data(), packet.size(), start + audio_frame * freq / 48000);
                }
                Sleep(4);
            }
        });
    }
    void StopFeed() {
        running = false;
        if (feeder.joinable()) feeder.join();
    }

    std::vector<std::wstring> Files() const {
        std::vector<std::wstring> out;
        for (const auto& e : std::filesystem::directory_iterator(out_dir)) out.push_back(e.path().wstring());
        std::sort(out.begin(), out.end());
        return out;
    }

    Ring                           ring;
    std::unique_ptr<AudioTrackHub> hub;
    SaveContext                    ctx;
    std::wstring                   out_dir;
    std::thread                    feeder;
    std::atomic<bool>              running{false};
    // RequestBarrier (test thread): the feeder drops a barrier with these params at its next
    // keyframe, and counts ticks from `tick_jump` further on from there.
    void RequestBarrier(std::shared_ptr<SegmentParams> params, uint64_t tick_jump = 0) {
        std::lock_guard<std::mutex> lock(barrier_mutex);
        barrier_params    = std::move(params);
        next_tick_offset  = tick_jump;
        barrier_requested = true;
    }
    std::mutex                     barrier_mutex;
    std::shared_ptr<SegmentParams> barrier_params;
    uint64_t                       next_tick_offset = 0;
    std::atomic<bool>              barrier_requested{false};
    std::atomic<int>               barriers_dropped{0};
    uint64_t                       tick_offset = 0;  // feeder thread only
};

RecordingSummary RecordFor(LiveRig& rig, double seconds, const std::function<void(Recorder&)>& midway = {}) {
    std::atomic<int> holds{0};
    Recorder recorder({&rig.ctx}, [&](bool on) { holds += on ? 1 : -1; });
    REQUIRE(recorder.Start(QpcNow()));
    CHECK(recorder.Active());
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds / 2));
    if (midway) midway(recorder);
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds / 2));
    CHECK(recorder.Seconds() > seconds * 0.9);
    const RecordingSummary s = recorder.StopAndWait();
    CHECK_FALSE(recorder.Active());
    CHECK(holds == 0);  // held while recording, released once done
    return s;
}

}  // namespace

TEST_CASE("recording: a live session becomes one playable file with its audio") {
    LiveRig rig(L"live");
    rig.StartFeed();
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));  // a GOP or more in the ring first
    const RecordingSummary s = RecordFor(rig, 3.0);
    rig.StopFeed();

    REQUIRE_MESSAGE(s.ok, s.error);
    REQUIRE(s.paths.size() == 1);
    CHECK(std::filesystem::path(s.paths[0]).filename().wstring() == L"rec Recording.mp4");
    // From the keyframe at or before the press (up to one GOP, 1 s, earlier) to the stop.
    CHECK(s.seconds >= 2.9);
    CHECK(s.seconds <= 4.2);

    const ProbeInfo info = Probe(s.paths[0]);
    REQUIRE_MESSAGE(info.ok, info.error);
    REQUIRE(info.Of("video").size() == 1);
    REQUIRE(info.Of("audio").size() == 1);
    CHECK(info.Of("audio")[0].title == "Desktop");
    const VideoFrames frames = ProbeVideoFrames(s.paths[0]);
    CHECK(frames.first_is_key);
    CHECK(static_cast<double>(frames.count) == doctest::Approx(s.seconds * 60).epsilon(0.05));
    const std::string errors = DecodeErrors(s.paths[0]);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);

    // The tone runs the whole way: audio as long as video, and present at both ends.
    const Pcm pcm = DecodeAudio(s.paths[0], 0);
    CHECK(pcm.Seconds() == doctest::Approx(s.seconds).epsilon(0.05));
    const size_t half = 24000;
    CHECK(ToneAmplitude(pcm, 440.0, 0, half) > 0.4);
    CHECK(ToneAmplitude(pcm, 440.0, pcm.Frames() - half, half) > 0.4);
}

TEST_CASE("recording: a rebuild with the same format continues in the same file") {
    LiveRig rig(L"same_format");
    rig.StartFeed();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    const RecordingSummary s = RecordFor(rig, 3.0, [&](Recorder&) { rig.RequestBarrier(FixtureParams(), 100000); });
    rig.StopFeed();
    CHECK(rig.barriers_dropped == 1);
    REQUIRE_MESSAGE(s.ok, s.error);
    REQUIRE(s.paths.size() == 1);
    CHECK(s.seconds == doctest::Approx(3.5).epsilon(0.25));  // the tick jump didn't stretch it
    const std::string errors = DecodeErrors(s.paths[0]);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
}

TEST_CASE("recording: a format change starts a second part") {
    LiveRig rig(L"new_format");
    rig.StartFeed();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    // Same stream, other declared params: enough to count as another format.
    const RecordingSummary s = RecordFor(rig, 3.0, [&](Recorder&) { rig.RequestBarrier(FixtureParams(321)); });
    rig.StopFeed();
    REQUIRE_MESSAGE(s.ok, s.error);
    REQUIRE(s.paths.size() == 2);
    CHECK(std::filesystem::path(s.paths[1]).filename().wstring() == L"rec Recording part 2.mp4");
    for (const auto& p : s.paths) {
        CAPTURE(Utf8(p));
        const ProbeInfo info = Probe(p);
        REQUIRE_MESSAGE(info.ok, info.error);
        CHECK(info.Of("audio").size() == 1);
        CHECK(ProbeVideoFrames(p).first_is_key);
    }
}

TEST_CASE("recording: a buffer re-Init mid-recording loses nothing it had and carries on") {
    LiveRig rig(L"reinit");
    rig.StartFeed();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    const RecordingSummary s = RecordFor(rig, 3.0, [&](Recorder&) { rig.ring.Init(16u << 20, 4u << 20); });
    rig.StopFeed();
    REQUIRE_MESSAGE(s.ok, s.error);
    REQUIRE(s.paths.size() == 1);
    CHECK(s.seconds == doctest::Approx(3.5).epsilon(0.25));
    const std::string errors = DecodeErrors(s.paths[0]);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
}

TEST_CASE("recording: a second Start while one runs is refused; Stop with none running does nothing") {
    LiveRig rig(L"refuse");
    Recorder recorder({&rig.ctx}, {});
    CHECK_FALSE(recorder.Stop(QpcNow()));
    REQUIRE(recorder.Start(QpcNow()));
    std::string why;
    CHECK_FALSE(recorder.Start(QpcNow(), &why));
    CHECK_FALSE(why.empty());
    const RecordingSummary s = recorder.StopAndWait();
    CHECK_FALSE(s.ok);  // nothing was fed: no footage, no file
    CHECK(s.paths.empty());
    CHECK(rig.Files().empty());
}

}  // namespace ombra::test

namespace ombra::test {

namespace {

// 4 s of the fixture with a silent AAC track, written in half-second batches through a journal.
struct JournaledFile {
    std::wstring file, journal;
};
JournaledFile WriteJournaled(const std::wstring& name, bool finish, size_t frames = 240,
                             const std::wstring& journals = L"journals") {
    const H264Fixture& fx = StandardFixture();
    JournaledFile out{TestOutputPath(L"recording\\crash\\" + name + L".mp4"),
                      TestOutputPath(L"recording\\crash\\" + journals + L"\\" + name + L".journal")};
    std::filesystem::create_directories(std::filesystem::path(out.file).parent_path());
    AudioTrackHub hub(QpcNow(), QpcFrequency(), 192, AudioTrackHub::SizeFor(10.0, 192, 0));
    hub.SetSources({{"Desktop", "desktop"}});
    const AudioTrackHub::SlotBatch probe = hub.CollectSlots(0, QpcNow(), false);
    REQUIRE_FALSE(probe.silent_frame.empty());
    Mp4StreamWriter::AudioTrackSpec spec;
    spec.name = "Desktop";
    spec.asc = probe.asc;
    spec.bitrate_bps = probe.bitrate_bps;

    Mp4StreamWriter w;
    REQUIRE(w.Open(out.file, fx.sps_pps, fx.width, fx.height, fx.fps, VideoCodec::H264, {}, {spec}, out.journal));
    CHECK(std::filesystem::exists(out.journal));
    size_t audio_frames = 0;
    for (uint64_t t = 0; t < frames; ++t) {
        const auto& au = fx.aus[t % fx.aus.size()];
        REQUIRE(w.WriteVideo(au.annexb, au.idr, t));
        if (t % 30 == 29) {
            for (const size_t want = static_cast<size_t>((t + 1) * 48000 / fx.fps / 1024); audio_frames < want; ++audio_frames)
                REQUIRE(w.WriteAudio(0, probe.silent_frame));
            REQUIRE(w.Flush());
        }
    }
    if (finish) REQUIRE(w.Finish());
    else w.AbandonForTest();
    return out;
}

}  // namespace

TEST_CASE("recording: a finished file deletes its journal") {
    const JournaledFile f = WriteJournaled(L"finished", true);
    CHECK_FALSE(std::filesystem::exists(f.journal));
    CHECK(ProbeVideoFrames(f.file).count == 240);
}

TEST_CASE("recording: a file a crash left without a moov is finished from its journal") {
    const JournaledFile f = WriteJournaled(L"crashed", false);
    REQUIRE(std::filesystem::exists(f.journal));
    CHECK_FALSE(Probe(f.file).ok);  // no moov: nothing plays it

    Mp4StreamWriter::RecoveredStream r;
    std::string error;
    REQUIRE_MESSAGE(Mp4StreamWriter::Recover(f.journal, &r, &error), error);
    CHECK(r.path == f.file);
    CHECK(r.seconds == doctest::Approx(4.0).epsilon(0.01));
    const ProbeInfo info = Probe(f.file);
    REQUIRE_MESSAGE(info.ok, info.error);
    CHECK(info.Of("audio").size() == 1);
    CHECK(ProbeVideoFrames(f.file).count == 240);
    const std::string errors = DecodeErrors(f.file);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
}

TEST_CASE("recording: recovery stops at the last sample that reached the disk and drops a torn record") {
    const JournaledFile f = WriteJournaled(L"torn", false, 150);
    // The crash hit mid-write: half a record in the journal, stray bytes after the last sample.
    {
        std::ofstream j(f.journal, std::ios::binary | std::ios::app);
        const char half[5] = {'V', 1, 2, 3, 4};
        j.write(half, sizeof(half));
        std::ofstream m(f.file, std::ios::binary | std::ios::app);
        const std::string junk(3000, '\x55');
        m.write(junk.data(), static_cast<std::streamsize>(junk.size()));
    }
    Mp4StreamWriter::RecoveredStream r;
    std::string error;
    REQUIRE_MESSAGE(Mp4StreamWriter::Recover(f.journal, &r, &error), error);
    CHECK(ProbeVideoFrames(f.file).count == 150);
    const std::string errors = DecodeErrors(f.file);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
}

TEST_CASE("recording: the start-up pass finishes every journal it finds and removes it") {
    const JournaledFile a = WriteJournaled(L"pass_a", false, 120, L"startup");
    const JournaledFile b = WriteJournaled(L"pass_b", false, 60, L"startup");
    // A journal whose file is gone is dropped, not retried forever.
    const std::wstring orphan = TestOutputPath(L"recording\\crash\\startup\\orphan.journal");
    std::filesystem::rename(b.journal, orphan);
    std::filesystem::remove(b.file);  // the orphan's file is gone

    const auto done = RecoverInterruptedRecordings(TestOutputPath(L"recording\\crash\\startup"));
    REQUIRE(done.size() == 1);
    CHECK(done[0].path == a.file);
    CHECK(ProbeVideoFrames(a.file).count == 120);
    CHECK_FALSE(std::filesystem::exists(a.journal));
    CHECK_FALSE(std::filesystem::exists(orphan));
}

TEST_CASE("recording: a Recorder with a journal folder leaves no journal after a clean stop") {
    LiveRig rig(L"journal_clean");
    const std::wstring dir = TestOutputPath(L"recording\\journal_clean_journals");
    std::filesystem::create_directories(dir);
    rig.StartFeed();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    Recorder recorder({&rig.ctx}, {}, dir);
    REQUIRE(recorder.Start(QpcNow()));
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK_FALSE(std::filesystem::is_empty(dir));  // the part's journal while it records
    const RecordingSummary s = recorder.StopAndWait();
    rig.StopFeed();
    REQUIRE_MESSAGE(s.ok, s.error);
    CHECK(std::filesystem::is_empty(dir));
}

}  // namespace ombra::test

namespace ombra::test {

namespace {

// The file's chapters as ffprobe reads them: start seconds and title, in order.
std::vector<std::pair<double, std::string>> Chapters(const std::wstring& file) {
    const ProcessResult r = RunProcess(Quote(FfprobePath()) + L" -v error -show_chapters -of csv=p=0 " + Quote(file));
    std::vector<std::pair<double, std::string>> out;
    std::string line;
    for (char c : r.out + "\n") {
        if (c != '\n') {
            if (c != '\r') line += c;
            continue;
        }
        // id,time_base,start,start_time,end,end_time,title
        std::vector<std::string> f;
        size_t from = 0;
        for (size_t at; (at = line.find(',', from)) != std::string::npos; from = at + 1) f.push_back(line.substr(from, at - from));
        f.push_back(line.substr(from));
        if (f.size() >= 7) out.push_back({std::atof(f[3].c_str()), f[6]});
        line.clear();
    }
    return out;
}

}  // namespace

TEST_CASE("recording: markers become chapters, and survive a crash recovery") {
    const H264Fixture& fx = StandardFixture();
    for (const bool crash : {false, true}) {
        CAPTURE(crash);
        const std::wstring file = TestOutputPath(crash ? L"recording\\marks_crash.mp4" : L"recording\\marks.mp4");
        const std::wstring journal = TestOutputPath(crash ? L"recording\\marks_crash.journal" : L"recording\\marks.journal");
        std::filesystem::create_directories(std::filesystem::path(file).parent_path());
        Mp4StreamWriter w;
        REQUIRE(w.Open(file, fx.sps_pps, fx.width, fx.height, fx.fps, VideoCodec::H264, {}, {}, journal));
        for (uint64_t t = 0; t < 240; ++t) {
            const auto& au = fx.aus[t % fx.aus.size()];
            REQUIRE(w.WriteVideo(au.annexb, au.idr, t));
            if (t == 150) w.AddMarker(2.5, "Bookmark 2");
            if (t == 160) w.AddMarker(1.25, "Bookmark 1");  // out of order: sorted
            if (t % 30 == 29) REQUIRE(w.Flush());
        }
        if (crash) {
            w.AbandonForTest();
            std::string error;
            REQUIRE_MESSAGE(Mp4StreamWriter::Recover(journal, nullptr, &error), error);
        } else {
            REQUIRE(w.Finish());
        }
        const auto ch = Chapters(file);
        REQUIRE(ch.size() == 2);
        CHECK(ch[0].first == doctest::Approx(1.25));
        CHECK(ch[0].second == "Bookmark 1");
        CHECK(ch[1].first == doctest::Approx(2.5));
        CHECK(ch[1].second == "Bookmark 2");
        CHECK(DecodeErrors(file).empty());

        // The Clips screen reads them, and a trim keeps the ones it covers, moved to its own time.
        ClipInfo info;
        std::string read_error;
        REQUIRE_MESSAGE(ReadClipInfo(file, info, &read_error), read_error);
        REQUIRE(info.chapters.size() == 2);
        CHECK(info.chapters[0].seconds == doctest::Approx(1.25));
        const std::wstring trimmed = TestOutputPath(crash ? L"recording\\marks_crash_trim.mp4" : L"recording\\marks_trim.mp4");
        const TrimResult r = TrimClip(file, trimmed, 2.0, 4.0);  // a keyframe: starts right there
        REQUIRE_MESSAGE(r.ok, r.error);
        const auto kept = Chapters(trimmed);
        REQUIRE(kept.size() == 1);
        CHECK(kept[0].first == doctest::Approx(0.5));
        CHECK(kept[0].second == "Bookmark 2");
    }
}

TEST_CASE("recording: a bookmark pressed while recording lands at that moment of the file") {
    LiveRig rig(L"bookmark");
    rig.StartFeed();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    Recorder recorder({&rig.ctx}, {});
    CHECK_FALSE(recorder.Bookmark(QpcNow()));  // none running
    const int64_t pressed = QpcNow();
    REQUIRE(recorder.Start(pressed));
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    const int64_t mark = QpcNow();
    REQUIRE(recorder.Bookmark(mark));
    CHECK(recorder.Bookmarks() == 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    const RecordingSummary s = recorder.StopAndWait();
    rig.StopFeed();
    REQUIRE_MESSAGE(s.ok, s.error);
    const auto ch = Chapters(s.paths.at(0));
    REQUIRE(ch.size() == 1);
    CHECK(ch[0].second == "Bookmark 1");
    // The file starts at the keyframe at or before the press (up to a 1 s GOP earlier).
    const double after_press = static_cast<double>(mark - pressed) / static_cast<double>(QpcFrequency());
    CHECK(ch[0].first >= after_press - 0.05);
    CHECK(ch[0].first <= after_press + 1.05);
}

}  // namespace ombra::test
