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
#pragma once

#include "ombra/addon_manifest.h"
#include "ombra/pipe.h"

#include <windows.h>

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
};

class AddonHost {
public:
    // Serves a started add-on's connection (PipeServer::ServeAddon); false refuses it.
    using Serve = std::function<bool(HANDLE pipe, PipeCaller caller)>;
    // A run ended (on a thread-pool thread). Not called for runs ended by Stop.
    using OnEnd = std::function<void(const std::string& id, const AddonRunEnd& end)>;

    explicit AddonHost(Serve serve, OnEnd on_end = nullptr);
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
    // Ends every running add-on and waits until none of its callbacks run. Further runs are refused.
    void Stop();

private:
    struct Run;
    static void CALLBACK OnProcessExit(PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT);
    void Exited(Run* run);
    // Counts a crash of `id`; true when that turned it off.
    bool Strike(const std::string& id);

    Serve                                         serve_;
    OnEnd                                         on_end_;
    mutable std::mutex                            mutex_;
    std::condition_variable                       ended_;       // ending_ or starting_ dropped
    int                                           ending_ = 0;  // exits being reported (Exited)
    std::vector<std::string>                      starting_;    // ids being launched, unlocked
    bool                                          stopped_ = false;
    std::vector<InstalledAddon>                   installed_;
    std::vector<std::unique_ptr<Run>>             runs_;
    std::map<std::string, std::deque<ULONGLONG>> strikes_;  // crash times per id, within the window
};

}  // namespace ombra
