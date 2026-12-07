// The engine's add-ons (spec-addons "Lifecycle", "Consent"): which are installed, which the user
// allowed, and starting one for a trigger.
//
// Nothing runs and nothing is held until a trigger starts an add-on: Scan reads the manifests
// once, approvals are read when a run asks. A running add-on's exit is waited on by the system
// thread pool, not a thread of ours.
//
// Approval is per add-on id, its entry's SHA-256, the scopes and the access level the user
// allowed: an add-on whose entry changed, or whose manifest asks for more scopes or full access
// than was allowed, doesn't start. It is granted the scopes its manifest asks for (never one it
// stopped declaring). An add-on that crashes kAddonStrikes times within kAddonStrikeWindowMs is
// turned off (saved with its approval) until it is allowed again.
//
// A clip action runs on one clip inside the clips folder, held busy for the run (ClipBusyLock). A
// confined add-on can't open it by path: clip_read hands it a read-only handle, clip_write a handle
// to a hidden file beside it (DerivedClip) that becomes a clip only when finished and readable;
// whatever a run leaves unfinished is deleted. Cancel ends the process (kAddonCancelledExit).
#pragma once

#include "ombra/addon_manifest.h"
#include "ombra/pipe.h"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ombra {

inline constexpr int       kAddonStrikes        = 3;
inline constexpr ULONGLONG kAddonStrikeWindowMs = 5 * 60 * 1000;
inline constexpr size_t    kMaxRunningAddons    = 4;  // at once, one run per add-on
inline constexpr size_t    kAddonLabelMaxBytes  = 32;   // clip_write's "label"
inline constexpr size_t    kAddonProgressTextMaxBytes = 128;
// How long clip_write_finish waits for a frame pass's export to exit.
inline constexpr DWORD     kFramePassFinishWaitMs = 15000;

struct AddonApproval {
    std::string id;
    std::string entry_sha256;  // lowercase hex
    AddonScopes scopes = 0;
    AddonAccess access = AddonAccess::kConfined;
    bool        disabled = false;  // turned off after crashing (kAddonStrikes)
};

// <add-ons root>\approvals.json.
std::wstring              AddonApprovalsPath();
std::vector<AddonApproval> LoadAddonApprovals();  // empty when missing or unreadable
bool                      SaveAddonApprovals(const std::vector<AddonApproval>& approvals);
// Allows `addon` as installed now (its entry's hash, its manifest's scopes and access), turning it
// back on if it was off. The install step and the add-on UI call it once the user said yes.
bool ApproveAddon(const InstalledAddon& addon, std::string& error);
// Why `manifest` may not start under `approval` (one sentence for the user), or null when it may.
// The entry's hash is checked at launch.
const char* AddonApprovalProblem(const AddonManifest& manifest, const AddonApproval* approval);

// An exception's or a fast fail's exit (0xC0000005, 0xC0000409...): an NTSTATUS of error severity.
// Not a negative return (-1 is 0xFFFFFFFF), which is the add-on reporting a failure.
constexpr bool AddonExitIsCrash(DWORD exit_code) { return (exit_code & 0xF0000000u) == 0xC0000000u; }

// How a run ended.
struct AddonRunEnd {
    DWORD exit_code = 0;
    bool  crashed   = false;  // AddonExitIsCrash: a strike
    bool  disabled  = false;  // that strike turned it off
    bool  cancelled = false;  // the user ended it (Cancel): never a strike
    std::wstring written;     // the clip it made (clip_write), if it finished one
    std::string  name;        // the add-on's display name, for the toast
};

// A run in progress, as the overlay shows it.
struct AddonRunInfo {
    std::string  id;
    std::string  name;
    std::string  action;
    std::wstring clip;           // as RunClipAction was given it, so the overlay finds its tile
    double       fraction = -1;  // 0..1 from its last `progress`, -1 when it gave none
    std::string  text;           // from its last `progress`
};

// The exit code of a run the user cancelled.
inline constexpr DWORD kAddonCancelledExit = ERROR_CANCELLED;

class AddonHost {
public:
    // Serves a started add-on's connection (PipeServer::ServeAddon); false refuses it.
    using Serve = std::function<bool(HANDLE pipe, PipeCaller caller)>;
    // A run ended (on a thread-pool thread). Not called for runs ended by Stop.
    using OnEnd = std::function<void(const std::string& id, const AddonRunEnd& end)>;
    // The clips folder (output.root resolved), read at each start: a clip action runs only on a
    // file inside it.
    using ClipsRoot = std::function<std::wstring()>;

    AddonHost(Serve serve, ClipsRoot clips_root, OnEnd on_end = nullptr);
    ~AddonHost();  // Stop()
    AddonHost(const AddonHost&)            = delete;
    AddonHost& operator=(const AddonHost&) = delete;

    // Reads the installed add-ons' manifests (engine start).
    void Scan();
    std::vector<InstalledAddon> Installed() const;

    // Starts add-on `id` for its clip action `action` on the clip at `clip`. False with `error`
    // set (one sentence for the user) when it can't.
    bool RunClipAction(const std::string& id, const std::string& action, const std::wstring& clip,
                       std::string& error);

    size_t Running() const;
    std::vector<AddonRunInfo> Runs() const;
    // Runs ended since the engine started: a change means a clip may have been made (the overlay
    // relists), even by a run too short for any Runs() to see.
    uint64_t EndedRuns() const { return ended_runs_.load(); }
    // Ends add-on `id`'s run at once; what it was writing is deleted. False when it isn't running.
    bool Cancel(const std::string& id);
    // Ends every running add-on and waits until none of its callbacks run. Further runs are refused.
    void Stop();

    // A run's requests over its connection (PipeCaller::addon_run_id), as the reply's fields:
    // "ok" false with "error" and "message" when refused. The scope each needs is checked before
    // (pipe.cpp AddonRefusal).
    // clip_read: the clip's path and facts, and a read-only handle to it in the add-on's process.
    JsonValue ClipRead(uint64_t run_id, const JsonValue& req);
    // clip_write {"label"}: a handle to a new file it writes the derived clip into (DerivedClip).
    JsonValue ClipWrite(uint64_t run_id, const JsonValue& req);
    // clip_write_finish: that file becomes a clip beside the source; its path.
    JsonValue ClipWriteFinish(uint64_t run_id, const JsonValue& req);
    // progress {"fraction", "text"}: what the run's toast shows.
    JsonValue Progress(uint64_t run_id, const JsonValue& req);
    // frame_pass {"label", "fps"}: starts `ombra.exe export` on the clip, writing the run's derived
    // clip with the add-on changing its frames (frame_pass.h); the reply's handle is the add-on's
    // end of the pipe to it. clip_write_finish then waits for the export to end.
    JsonValue FramePass(uint64_t run_id, const JsonValue& req);

    // The exe that runs frame passes (`export`): this process's own by default (ombra.exe); tests
    // point it at the one built beside them.
    void SetExporter(std::wstring exe) { exporter_ = std::move(exe); }

private:
    struct Run;
    struct RunState;
    static void CALLBACK OnProcessExit(PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT);
    void Exited(Run* run);
    // Counts a crash of `id`; true when that turned it off.
    bool Strike(const std::string& id);
    std::shared_ptr<RunState> StateOf(uint64_t run_id) const;
    // Ends a run's requests: deletes an unfinished clip, lets go of its source.
    static std::wstring EndState(RunState& state);

    Serve                                         serve_;
    ClipsRoot                                     clips_root_;
    std::wstring                                  exporter_;
    OnEnd                                         on_end_;
    uint64_t                                      next_run_id_ = 1;
    std::map<uint64_t, std::shared_ptr<RunState>> states_;  // by run id, from before its connection is served
    mutable std::mutex                            mutex_;
    std::condition_variable                       ended_;       // ending_ or starting_ dropped
    int                                           ending_ = 0;  // exits being reported (Exited)
    std::atomic<uint64_t>                         ended_runs_{0};
    std::vector<std::string>                      starting_;    // ids being launched, unlocked
    bool                                          stopped_ = false;
    std::vector<InstalledAddon>                   installed_;
    std::vector<std::unique_ptr<Run>>             runs_;
    std::map<std::string, std::deque<ULONGLONG>> strikes_;  // crash times per id, within the window
};

}  // namespace ombra
