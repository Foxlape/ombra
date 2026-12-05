#include "ombra/recording.h"

#include "ombra/audio_tracks.h"
#include "ombra/config.h"
#include "ombra/controller.h"
#include "ombra/log.h"
#include "ombra/mux.h"
#include "ombra/ring.h"
#include "ombra/save.h"
#include "ombra/supervisor.h"
#include "ombra/telemetry.h"
#include "ombra/util.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace ombra {

namespace {

bool SameFormat(const SegmentParams& a, const SegmentParams& b) {
    return a.codec == b.codec && a.width == b.width && a.height == b.height && a.fps == b.fps &&
           a.picture_width == b.picture_width && a.picture_height == b.picture_height &&
           a.codec_header == b.codec_header;
}

}  // namespace

// One monitor's recording, on its own thread.
struct Recorder::Session {
    SaveContext* ctx = nullptr;
    int64_t      t_start = 0;
    std::atomic<int64_t> stop_qpc{(std::numeric_limits<int64_t>::max)()};
    HANDLE       wake = nullptr;
    std::thread  thread;

    // Naming, fixed at Start so every part lands beside the first.
    std::wstring root;
    std::wstring game;
    std::string  filename_template;
    SYSTEMTIME   when{};
    std::wstring journal_dir;

    // Bookmarks pressed and not yet in the file (Recorder::Bookmark, any thread).
    std::mutex           marks_mutex;
    std::vector<std::pair<int64_t, int>> pending_marks;  // qpc, number
    int64_t              part_first_qpc = 0;  // the open part's first frame, time zero of its file

    // Results, read by the finisher after the thread ends.
    std::vector<std::wstring> paths;
    double                    seconds = 0;  // finished parts
    std::atomic<uint64_t>     bytes{0};      // finished parts + the open one
    uint64_t                  closed_bytes = 0;
    bool                      ok = true;
    std::string               error;

    // The open part.
    std::unique_ptr<Mp4StreamWriter>     writer;
    std::shared_ptr<const SegmentParams> params;
    uint32_t                             fps = 60;
    int                                  part = 0;
    bool                                 have_sample = false;
    int64_t                              last_qpc = 0;
    uint64_t                             last_index = 0;
    uint64_t                             rec_tick = 0;
    int64_t                              next_slot = 0;
    std::vector<std::string>             track_keys;
    std::vector<uint8_t>                 silent_frame;
    bool                                 covering = true;  // the first part reaches back to the press
    int64_t                              resume_from = 0;   // where a part with no writer starts

    ~Session() {
        if (thread.joinable()) thread.join();
        if (wake) CloseHandle(wake);
    }

    void Fail(const std::string& why) {
        if (ok) error = why;
        ok = false;
        Log::Error("recording: %s", why.c_str());
    }

    void Run() {
        Log::SetThreadName("recording");
        ComInit com;  // CollectSlots may encode the last few ms itself (the AAC MFT is COM)
        resume_from = t_start;
        for (;;) {
            const int64_t stop = stop_qpc.load(std::memory_order_acquire);
            const bool    stopping = stop != (std::numeric_limits<int64_t>::max)();
            if (stopping) {
                // The press's own frame is still in the encoder: let it reach the ring.
                const int64_t settle = stop + QpcFrequency() * kStopSettleMs / 1000;
                while (QpcNow() < settle) Sleep(20);
            }
            const int64_t now = QpcNow();
            Pass(stopping ? stop : now, stopping);
            if (writer) {
                if (!writer->Flush()) Fail("couldn't write the recording (disk full or removed)");
                bytes.store(closed_bytes + writer->Bytes(), std::memory_order_release);
            }
            if (stopping || !ok) break;
            WaitForSingleObject(wake, kChunkMs);
        }
        ClosePart();
    }

    // Everything up to `cap`: video from the ring, audio up to `cap` on the last pass and a second
    // behind it otherwise.
    void Pass(int64_t cap, bool final) {
        Ring& ring = *ctx->ring;
        if (!writer) {
            RingPin pin = covering ? ring.PinCovering(resume_from, cap) : ring.Pin(resume_from, cap);
            if (pin.empty()) return;  // nothing recorded yet (the pipeline is still arming)
            covering = false;
            if (!OpenPart(pin)) return;
            WriteVideo(pin, false);
        } else {
            RingContinuation c;
            RingPin pin = ring.PinAfter(last_qpc, cap, &c);
            if (c.gap) {
                // Lost before it was read: carry on from the next keyframe, in this part when it's
                // the same format. Until one arrives, every pass lands here and finds none.
                RingPin again = ring.Pin(last_qpc + 1, cap);
                if (!again.empty()) {
                    Log::Warn("recording: footage was lost before it was read; continuing at the next keyframe");
                    ContinueOrSplit(again);
                }
            } else {
                WriteVideo(pin, true);
                if (ok && c.next_barrier_qpc < cap) {
                    // The segment ended: the next one starts at its barrier's keyframe.
                    RingPin next = ring.Pin(c.next_barrier_qpc, cap);
                    if (!next.empty()) ContinueOrSplit(next);
                }
            }
        }
        if (!writer || !ok) return;
        ApplyMarks();
        const int64_t lag = static_cast<int64_t>(kAudioLagSeconds * static_cast<double>(QpcFrequency()));
        WriteAudio(final ? cap : (std::min)(cap, QpcNow() - lag), final);
    }

    // Pending bookmarks into the open part, once it has a first frame to measure from.
    void ApplyMarks() {
        if (!writer || !have_sample) return;
        std::vector<std::pair<int64_t, int>> marks;
        {
            std::lock_guard<std::mutex> lock(marks_mutex);
            marks.swap(pending_marks);
        }
        for (const auto& [qpc, n] : marks) {
            const double at = (std::max)(0.0, static_cast<double>(qpc - part_first_qpc) / static_cast<double>(QpcFrequency()));
            writer->AddMarker(at, "Bookmark " + std::to_string(n));
            Log::Info("recording: bookmark %d at %.2f s of part %d", n, at, part);
        }
    }

    std::shared_ptr<const SegmentParams> ParamsOf(const RingPin& pin) const {
        if (pin.Params()) return pin.Params();
        auto live = ctx->supervisor ? ctx->supervisor->CurrentParams() : PipelineSupervisor::PipelineParams{};
        auto fallback = std::make_shared<SegmentParams>();
        fallback->codec_header   = std::move(live.codec_header);
        fallback->codec          = live.codec;
        fallback->width          = live.width;
        fallback->height         = live.height;
        fallback->picture_width  = live.picture_width;
        fallback->picture_height = live.picture_height;
        fallback->fps            = live.fps;
        return fallback;
    }

    // `pin` starts at a keyframe after a hole or a barrier.
    void ContinueOrSplit(RingPin& pin) {
        auto next = ParamsOf(pin);
        if (params && SameFormat(*params, *next)) {
            WriteVideo(pin, false);
            return;
        }
        Log::Info("recording: the video format changed (%ux%u -> %ux%u); starting part %d", params ? params->width : 0,
                  params ? params->height : 0, next->width, next->height, part + 1);
        ClosePart();
        if (OpenPart(pin)) WriteVideo(pin, false);
    }

    bool OpenPart(const RingPin& pin) {
        params = ParamsOf(pin);
        fps    = params->fps ? params->fps : ctx->fps.load();
        if (!fps) fps = 60;
        ++part;
        const std::wstring suffix = part == 1 ? L" Recording" : L" Recording part " + std::to_wstring(part);
        const std::wstring path = FreeClipPath(root, filename_template, game, ctx->monitor_suffix, when, suffix, L".mp4");

        std::vector<Mp4StreamWriter::AudioTrackSpec> specs;
        track_keys.clear();
        silent_frame.clear();
        next_slot = 0;
        if (ctx->audio) {
            uint32_t skip = 0;
            next_slot = ctx->audio->SlotAt(pin.front().qpc, &skip);
            // An empty batch (end at the first slot): just the tracks and their format.
            AudioTrackHub::SlotBatch b = ctx->audio->CollectSlots(next_slot, pin.front().qpc, false);
            if (!b.silent_frame.empty()) {
                silent_frame = b.silent_frame;
                for (const auto& t : b.tracks) {
                    Mp4StreamWriter::AudioTrackSpec s;
                    s.name         = t.name;
                    s.sample_rate  = AudioTrackHub::kSampleRate;
                    s.bitrate_bps  = b.bitrate_bps;
                    s.asc          = b.asc;
                    s.skip_samples = skip;
                    specs.push_back(std::move(s));
                    track_keys.push_back(t.key);
                }
            }
        }

        writer = std::make_unique<Mp4StreamWriter>();
        std::wstring journal;
        if (!journal_dir.empty()) {
            static std::atomic<uint32_t> serial{0};
            journal = journal_dir + L"\\" + std::to_wstring(QpcNow()) + L"-" + std::to_wstring(serial.fetch_add(1)) +
                      L".journal";
        }
        if (!writer->Open(path, params->codec_header, params->width, params->height, fps, params->codec,
                          {params->picture_width, params->picture_height}, specs, journal)) {
            writer.reset();
            Fail("couldn't create \"" + NarrowUtf8(path) + "\"");
            return false;
        }
        paths.push_back(path);
        have_sample = false;
        rec_tick    = 0;
        Log::Info("recording: part %d -> %ls (%ux%u %s, %u fps, %zu audio tracks)", part, path.c_str(), params->width,
                  params->height, VideoCodecName(params->codec), fps, specs.size());
        return true;
    }

    // `continuous`: the window follows the last one with nothing between, so tick indices time it.
    // Otherwise (a part's first window, after a hole or a barrier) the first AU is timed from QPC.
    void WriteVideo(RingPin& pin, bool continuous) {
        std::vector<uint8_t> bytes_buf;
        const int64_t freq = QpcFrequency();
        for (const AuDescriptor& d : pin) {
            if (!pin.ReadInto(d, bytes_buf)) return;  // broke under us: the next pass sees the gap
            uint64_t delta = 0;
            if (have_sample) {
                const double by_qpc = static_cast<double>(d.qpc - last_qpc) * fps / static_cast<double>(freq);
                const uint64_t qpc_ticks = static_cast<uint64_t>((std::max)(1.0, std::round(by_qpc)));
                // Ticks time it within a segment (held frames are skipped ticks), unless they
                // disagree with the clock by over a second: then the clock does, as across a hole.
                const bool ticks_agree = d.index > last_index &&
                                         std::fabs(static_cast<double>(d.index - last_index) - by_qpc) <= fps;
                delta = continuous && ticks_agree ? d.index - last_index : qpc_ticks;
            }
            rec_tick += delta;
            if (!writer->WriteVideo(bytes_buf, d.is_keyframe, rec_tick)) {
                Fail("couldn't write the recording (disk full or removed)");
                return;
            }
            pin.ReleaseThrough(d);
            if (!have_sample) part_first_qpc = d.qpc;
            have_sample = true;
            continuous  = true;
            last_qpc    = d.qpc;
            last_index  = d.index;
        }
    }

    void WriteAudio(int64_t end_qpc, bool through_end) {
        if (!ctx->audio || track_keys.empty()) return;
        AudioTrackHub::SlotBatch b = ctx->audio->CollectSlots(next_slot, end_qpc, through_end);
        const size_t n = static_cast<size_t>((std::max)(int64_t{0}, b.end_slot - next_slot));
        for (size_t i = 0; i < track_keys.size(); ++i) {
            const auto it = std::find_if(b.tracks.begin(), b.tracks.end(),
                                         [&](const AudioTrackHub::SlotTrack& t) { return t.key == track_keys[i]; });
            for (size_t k = 0; k < n; ++k) {
                // A track removed in Settings mid-recording goes on as silence.
                const std::vector<uint8_t>& frame =
                    (it != b.tracks.end() && k < it->frames.size()) ? it->frames[k] : silent_frame;
                if (!writer->WriteAudio(i, frame)) {
                    Fail("couldn't write the recording (disk full or removed)");
                    return;
                }
            }
        }
        next_slot = (std::max)(next_slot, b.end_slot);
    }

    void ClosePart() {
        if (!writer) return;
        ApplyMarks();  // pressed just before the stop: still this part's
        // Audio through the end of the last frame, so both tracks end together.
        if (ok && have_sample) WriteAudio(last_qpc + QpcFrequency() / (std::max)(fps, 1u), true);
        const bool had_video = writer->VideoSamples() > 0;
        const bool finished  = writer->Finish();
        if (had_video) seconds += writer->VideoSeconds();
        closed_bytes += writer->Bytes();
        bytes.store(closed_bytes, std::memory_order_release);
        if (!had_video) paths.pop_back();  // the writer deleted the empty file
        else if (!finished) Fail("couldn't finish \"" + NarrowUtf8(paths.back()) + "\"");
        writer.reset();
        resume_from = last_qpc + 1;
    }
};

Recorder::Recorder(std::vector<SaveContext*> contexts, std::function<void(bool)> hold_armed, std::wstring journal_dir)
    : contexts_(std::move(contexts)), hold_armed_(std::move(hold_armed)), journal_dir_(std::move(journal_dir)) {}

Recorder::~Recorder() {
    StopAndWait();
    std::lock_guard<std::mutex> lock(mutex_);
    if (finisher_.joinable()) finisher_.join();
}

bool Recorder::Start(int64_t t_start, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto refuse = [&](const char* why) {
        if (error) *error = why;
        Log::Warn("recording: not started: %s", why);
        return false;
    };
    if (active_.load() || finishing_.load()) return refuse("a recording is already running");
    if (contexts_.empty()) return refuse("nothing to record");
    if (finisher_.joinable()) finisher_.join();

    std::string output_root, filename_template;
    bool per_game = false;
    {
        std::lock_guard<std::mutex> cfg_lock(LiveConfigMutex());
        output_root       = contexts_.front()->output_root;
        filename_template = contexts_.front()->output_filename;
        per_game          = contexts_.front()->per_game_folders;
    }
    const std::wstring game = contexts_.front()->controller ? contexts_.front()->controller->CurrentGameFolder() : L"";
    auto with_game = [&](std::wstring root) {
        if (per_game && !game.empty()) root += L"\\" + game;
        return root;
    };
    std::wstring root = with_game(ResolveOutputRoot(output_root));
    if (!FolderTakesFile(root + L"\\recording", kMinFreeBytes)) {
        const std::wstring& fallback = contexts_.front()->fallback_root;
        const std::wstring  other    = fallback.empty() ? L"" : with_game(fallback);
        if (other.empty() || !FolderTakesFile(other + L"\\recording", kMinFreeBytes))
            return refuse("the clips folder can't take a recording (drive missing, disk full or read-only)");
        Log::Warn("recording: \"%ls\" can't take it; recording to \"%ls\"", root.c_str(), other.c_str());
        root = other;
    }

    if (hold_armed_) hold_armed_(true);
    const SYSTEMTIME when = LocalTimeAtQpcForName(t_start);
    for (SaveContext* ctx : contexts_) {
        auto s = std::make_unique<Session>();
        s->ctx               = ctx;
        s->t_start           = t_start;
        s->wake              = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        s->root              = root;
        s->game              = game;
        s->filename_template = filename_template;
        s->when              = when;
        s->journal_dir       = journal_dir_;
        Session* raw = s.get();
        s->thread = std::thread([raw] { raw->Run(); });
        sessions_.push_back(std::move(s));
    }
    started_qpc_.store(t_start, std::memory_order_release);
    bookmarks_.store(0, std::memory_order_release);
    active_.store(true, std::memory_order_release);
    Log::Info("recording: started (%zu monitor%s) in \"%ls\"", contexts_.size(), contexts_.size() == 1 ? "" : "s",
              root.c_str());
    Telemetry::Event("recording_start", "monitors=%zu", contexts_.size());
    return true;
}

bool Recorder::Stop(int64_t t_stop, std::function<void(const RecordingSummary&)> done) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_.load()) return false;
    finishing_.store(true, std::memory_order_release);
    active_.store(false, std::memory_order_release);
    for (auto& s : sessions_) {
        s->stop_qpc.store(t_stop, std::memory_order_release);
        SetEvent(s->wake);
    }
    if (finisher_.joinable()) finisher_.join();  // a previous finisher is long done (finishing_ was false)
    finisher_ = std::thread([this, done = std::move(done)] {
        Log::SetThreadName("recording-finish");
        std::vector<std::unique_ptr<Session>> sessions;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            sessions.swap(sessions_);
        }
        RecordingSummary summary;
        summary.ok = true;
        for (auto& s : sessions) {
            if (s->thread.joinable()) s->thread.join();
            summary.paths.insert(summary.paths.end(), s->paths.begin(), s->paths.end());
            summary.seconds = (std::max)(summary.seconds, s->seconds);
            summary.bytes += s->bytes.load();
            if (!s->ok) {
                if (summary.ok) summary.error = s->error;
                summary.ok = false;
            }
        }
        if (summary.paths.empty() && summary.ok) {
            summary.ok    = false;
            summary.error = "nothing was recorded";
        }
        sessions.clear();
        if (hold_armed_) hold_armed_(false);
        Log::Info("recording: %s, %.1f s, %.1f MB, %zu file%s%s%s", summary.ok ? "saved" : "FAILED", summary.seconds,
                  static_cast<double>(summary.bytes) / (1024.0 * 1024.0), summary.paths.size(),
                  summary.paths.size() == 1 ? "" : "s", summary.error.empty() ? "" : ": ", summary.error.c_str());
        Telemetry::Event(summary.ok ? "recording" : "recording_failed", "seconds=%.1f output_mb=%.2f files=%zu",
                         summary.seconds, static_cast<double>(summary.bytes) / (1024.0 * 1024.0), summary.paths.size());
        finishing_.store(false, std::memory_order_release);
        if (done) done(summary);
    });
    return true;
}

RecordingSummary Recorder::StopAndWait() {
    auto result = std::make_shared<RecordingSummary>();
    const bool stopped = Stop(QpcNow(), [result](const RecordingSummary& s) { *result = s; });
    std::thread finisher;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped || finisher_.joinable()) finisher = std::move(finisher_);
    }
    if (finisher.joinable()) finisher.join();
    return stopped ? *result : RecordingSummary{};
}

bool Recorder::Bookmark(int64_t qpc) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_.load()) return false;
    const int n = bookmarks_.fetch_add(1) + 1;
    for (auto& s : sessions_) {
        std::lock_guard<std::mutex> marks(s->marks_mutex);
        s->pending_marks.push_back({qpc, n});
        SetEvent(s->wake);  // into the file on this pass, not the next
    }
    Log::Info("recording: bookmark %d pressed", n);
    return true;
}

double Recorder::Seconds() const {
    if (!Active()) return 0;
    return static_cast<double>(QpcNow() - started_qpc_.load(std::memory_order_acquire)) /
           static_cast<double>(QpcFrequency());
}

std::vector<RecoveredRecording> RecoverInterruptedRecordings(const std::wstring& journal_dir) {
    std::vector<RecoveredRecording> done;
    if (journal_dir.empty()) return done;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((journal_dir + L"\\*.journal").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return done;
    std::vector<std::wstring> journals;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) journals.push_back(journal_dir + L"\\" + fd.cFileName);
    } while (FindNextFileW(find, &fd));
    FindClose(find);

    for (const std::wstring& j : journals) {
        Mp4StreamWriter::RecoveredStream r;
        std::string error;
        if (Mp4StreamWriter::Recover(j, &r, &error)) {
            Log::Info("recording: finished \"%ls\" after a crash (%.1f s, %llu samples)", r.path.c_str(), r.seconds,
                      static_cast<unsigned long long>(r.samples));
            done.push_back({r.path, r.seconds});
            DeleteFileW(j.c_str());
            continue;
        }
        const bool retry_later = error.find("disk full") != std::string::npos;
        Log::Warn("recording: couldn't finish \"%ls\" after a crash: %s%s", r.path.empty() ? j.c_str() : r.path.c_str(),
                  error.c_str(), retry_later ? " (tried again next start)" : "");
        if (!retry_later) DeleteFileW(j.c_str());
    }
    return done;
}

uint64_t Recorder::Bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t total = 0;
    for (const auto& s : sessions_) total += s->bytes.load(std::memory_order_acquire);
    return total;
}

}  // namespace ombra
