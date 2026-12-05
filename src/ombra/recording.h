// Recording: a whole session to a file, alongside the replay buffer (hotkeys.record, the tray, the
// overlay's Record button, the start_recording / stop_recording pipe commands).
//
// It records nothing of its own. The pipelines already encode into the replay ring and the audio hub
// already encodes every track into its rings, so a recording is one more reader of both: every
// kChunkMs it takes what arrived since its last pass (Ring::PinAfter, AudioTrackHub::CollectSlots)
// and appends it to an MP4 as it goes (Mp4StreamWriter). Costs no encode, no capture and no extra
// buffer: the disk write (the encoder's bitrate), the sample tables (about 1 MB an hour at 60 fps)
// and one thread per monitor that wakes twice a second.
//
// While a recording runs, the pipelines are held armed (BufferController::SetRecording): it records
// with Instant Replay switched off or no game open, as ShadowPlay's Record does.
//
// Parts: an MP4 holds one video format. A resolution, codec or encoder change (a ring barrier whose
// params differ) ends the file and starts "<name> Recording part 2". A rebuild with the same params,
// or footage the ring lost before it was read (a re-Init after a buffer-size change), continues in
// the same file from the next keyframe: the picture holds across the hole and audio stays in sync,
// since every sample is timed from QPC.
//
// Files go where clips go (output.root, per-game folders, output.filename), named "... Recording".
// Crashes: each part keeps a journal in `journal_dir` (Mp4StreamWriter's), and the next engine start
// finishes any file one was left for (RecoverInterruptedRecordings): it plays up to the last batch
// that reached the disk, half a second before the crash at most.
#pragma once

#include "ombra/reconfig.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ombra {

struct RecordingSummary {
    bool                      ok = false;     // every monitor's file finished
    std::vector<std::wstring> paths;          // every part of every monitor, in order
    double                    seconds = 0;    // the longest monitor's video
    uint64_t                  bytes = 0;
    std::string               error;          // the first failure, for the log and the toast
};

class Recorder {
public:
    static constexpr int kChunkMs = 500;
    // How far behind real time audio is read during the recording: past the hub's background lag
    // (AudioTrackHub::kLagSeconds), so a batch never forces a track ahead of a late packet.
    static constexpr double kAudioLagSeconds = 1.0;
    // After Stop, how long the last frames get to reach the ring before the final pass.
    static constexpr int kStopSettleMs = 200;
    // A recording needs at least this much room where it starts.
    static constexpr uint64_t kMinFreeBytes = 512ull << 20;

    // `contexts`: one per monitor, outliving the recorder (wmain's pipelines). `hold_armed` keeps the
    // pipelines recording while a recording runs (true at Start, false once it's done).
    // `journal_dir`: where parts keep their crash journals; empty: none (a crash loses the file).
    Recorder(std::vector<SaveContext*> contexts, std::function<void(bool)> hold_armed,
             std::wstring journal_dir = L"");
    ~Recorder();  // stops and finishes a running recording
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    // Starts recording from `t_start` (the press). False with `error` when one is already running or
    // finishing, or no folder can take a file.
    bool Start(int64_t t_start, std::string* error = nullptr);
    // Ends the recording at `t_stop` (the press); `done` runs once every file is finished, on a
    // recorder thread. False when none is running.
    bool Stop(int64_t t_stop, std::function<void(const RecordingSummary&)> done = {});
    // Stop and wait (engine shutdown). Returns the summary, or an empty one when none was running.
    RecordingSummary StopAndWait();
    // A bookmark at `qpc` (the press): a chapter "Bookmark N" in every monitor's file, at that moment
    // of it. False when no recording is running. Cheap: the recording threads write it.
    bool Bookmark(int64_t qpc);
    // Bookmarks in the running recording so far.
    int Bookmarks() const { return bookmarks_.load(std::memory_order_acquire); }

    // Running and not yet stopped.
    bool Active() const { return active_.load(std::memory_order_acquire); }
    // Stopped, still writing its last batch and moov.
    bool Finishing() const { return finishing_.load(std::memory_order_acquire); }
    // Seconds since Start; 0 when not recording.
    double Seconds() const;
    // Bytes written so far, all monitors.
    uint64_t Bytes() const;

private:
    struct Session;
    void Finish(std::function<void(const RecordingSummary&)> done);

    std::vector<SaveContext*>  contexts_;
    std::function<void(bool)>  hold_armed_;
    std::wstring               journal_dir_;

    mutable std::mutex                    mutex_;  // sessions_, the finisher thread
    std::vector<std::unique_ptr<Session>> sessions_;
    std::thread                           finisher_;
    std::atomic<bool>                     active_{false};
    std::atomic<bool>                     finishing_{false};
    std::atomic<int64_t>                  started_qpc_{0};
    std::atomic<int>                      bookmarks_{0};
};

// Finishes every recording a crash left unfinished, from the journals in `journal_dir`, and deletes
// each journal it's done with. A journal whose file is gone or held no video is dropped; one that
// couldn't be finished now (a full disk) stays for the next start. Returns the files finished.
struct RecoveredRecording {
    std::wstring path;
    double       seconds = 0;
};
std::vector<RecoveredRecording> RecoverInterruptedRecordings(const std::wstring& journal_dir);

}  // namespace ombra
