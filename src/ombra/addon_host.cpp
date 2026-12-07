#include "ombra/addon_host.h"

#include "ombra/addon_launch.h"
#include "ombra/json.h"
#include "ombra/log.h"
#include "ombra/update.h"
#include "ombra/util.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace ombra {

namespace {

namespace fs = std::filesystem;

constexpr uintmax_t kApprovalsMaxBytes = 1 << 20;

// Every read-modify-write of the approvals file (a crash's disable on a thread-pool thread, an
// approval from the pipe).
std::mutex g_approvals_mutex;

JsonValue ScopesJson(AddonScopes scopes) {
    JsonValue list = JsonValue::MakeArray();
    for (int bit = 0; bit < 32; ++bit) {
        const auto scope = static_cast<AddonScope>(1u << bit);
        if (HasScope(scopes, scope) && std::strcmp(AddonScopeName(scope), "?") != 0)
            list.arr.push_back(JsonValue::MakeStr(AddonScopeName(scope)));
    }
    return list;
}

// Unknown names are dropped: an approval never grants more than it names.
AddonScopes ScopesFrom(const JsonValue* list) {
    AddonScopes scopes = 0;
    if (!list || list->type != JsonValue::Type::Array) return 0;
    for (const JsonValue& name : list->arr) {
        if (name.type != JsonValue::Type::String || name.str == "?") continue;  // every unnamed bit's name
        for (int bit = 0; bit < 32; ++bit) {
            const auto scope = static_cast<AddonScope>(1u << bit);
            if (name.str == AddonScopeName(scope)) scopes |= static_cast<uint32_t>(scope);
        }
    }
    return scopes;
}

std::string StringOf(const JsonValue& obj, const char* key) {
    const JsonValue* v = obj.Find(key);
    return v && v->type == JsonValue::Type::String ? v->str : std::string();
}

std::vector<AddonApproval> LoadLocked() {
    std::vector<AddonApproval> out;
    const std::wstring         path = AddonApprovalsPath();
    std::error_code            ec;
    const uintmax_t            size = path.empty() ? 0 : fs::file_size(path, ec);
    if (path.empty() || ec || size > kApprovalsMaxBytes) return out;
    std::ifstream in(fs::path(path), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    JsonValue root;
    try {
        root = ParseJson(text);
    } catch (const std::string& e) {
        Log::Warn("addons: %ls is unreadable (%s): no add-on is allowed", path.c_str(), e.c_str());
        return out;
    }
    const JsonValue* list = root.Find("approved");
    if (!list || list->type != JsonValue::Type::Array) return out;
    for (const JsonValue& entry : list->arr) {
        AddonApproval a;
        a.id           = StringOf(entry, "id");
        a.entry_sha256 = StringOf(entry, "entry_sha256");
        if (!ValidAddonId(a.id) || a.entry_sha256.size() != 64) continue;
        a.scopes = ScopesFrom(entry.Find("scopes"));
        const std::string access = StringOf(entry, "access");
        if (access != "confined" && access != "full") continue;
        a.access                  = access == "full" ? AddonAccess::kFull : AddonAccess::kConfined;
        const JsonValue* disabled = entry.Find("disabled");
        a.disabled                = disabled && disabled->type == JsonValue::Type::Bool && disabled->b;
        out.push_back(std::move(a));
    }
    return out;
}

bool SaveLocked(const std::vector<AddonApproval>& approvals) {
    const std::wstring path = AddonApprovalsPath();
    if (path.empty() || !EnsureParentDir(path)) return false;
    JsonValue list = JsonValue::MakeArray();
    for (const AddonApproval& a : approvals) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("id", JsonValue::MakeStr(a.id));
        entry.Set("entry_sha256", JsonValue::MakeStr(a.entry_sha256));
        entry.Set("scopes", ScopesJson(a.scopes));
        entry.Set("access", JsonValue::MakeStr(a.access == AddonAccess::kFull ? "full" : "confined"));
        entry.Set("disabled", JsonValue::MakeBool(a.disabled));
        list.arr.push_back(std::move(entry));
    }
    JsonValue root = JsonValue::MakeObject();
    root.Set("approved", std::move(list));
    const std::wstring tmp = path + L".tmp";
    {
        std::ofstream out(fs::path(tmp), std::ios::binary | std::ios::trunc);
        WriteJson(out, root);
        out << '\n';
        if (!out) return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        Log::Warn("addons: couldn't save %ls (%lu)", path.c_str(), GetLastError());
        return false;
    }
    return true;
}

}  // namespace

std::wstring AddonApprovalsPath() {
    const std::wstring root = AddonsRoot();
    return root.empty() ? std::wstring() : root + L"\\approvals.json";
}

std::vector<AddonApproval> LoadAddonApprovals() {
    std::lock_guard<std::mutex> lock(g_approvals_mutex);
    return LoadLocked();
}

bool SaveAddonApprovals(const std::vector<AddonApproval>& approvals) {
    std::lock_guard<std::mutex> lock(g_approvals_mutex);
    return SaveLocked(approvals);
}

bool ApproveAddon(const InstalledAddon& addon, std::string& error) {
    AddonApproval a;
    a.id           = addon.manifest.id;
    a.entry_sha256 = Sha256File(addon.entry_path);
    a.scopes       = addon.manifest.scopes;
    a.access       = addon.manifest.access;
    if (a.entry_sha256.empty()) {
        error = "couldn't read the add-on";
        return false;
    }
    std::lock_guard<std::mutex> lock(g_approvals_mutex);
    std::vector<AddonApproval>  approvals = LoadLocked();
    std::erase_if(approvals, [&](const AddonApproval& old) { return old.id == a.id; });
    approvals.push_back(std::move(a));
    if (!SaveLocked(approvals)) {
        error = "couldn't save the add-on's permission";
        return false;
    }
    Log::Info("addons: %s allowed", addon.manifest.id.c_str());
    return true;
}

const char* AddonApprovalProblem(const AddonManifest& manifest, const AddonApproval* approval) {
    if (!approval) return "this add-on hasn't been allowed yet";
    if (approval->disabled) return "this add-on was turned off after it crashed repeatedly";
    if ((manifest.scopes & ~approval->scopes) != 0 || manifest.access != approval->access)
        return "this add-on asks for access it wasn't allowed";
    return nullptr;
}

struct AddonHost::Run {
    AddonHost*   host = nullptr;
    std::string  id;
    AddonProcess process;
    PTP_WAIT     wait = nullptr;
};

AddonHost::AddonHost(Serve serve, OnEnd on_end) : serve_(std::move(serve)), on_end_(std::move(on_end)) {}

AddonHost::~AddonHost() { Stop(); }

void AddonHost::Scan() {
    std::vector<InstalledAddon> found = ScanAddons(AddonsRoot(), kApiVersionMax);
    Log::Info("addons: %zu installed", found.size());
    std::lock_guard<std::mutex> lock(mutex_);
    installed_ = std::move(found);
}

std::vector<InstalledAddon> AddonHost::Installed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return installed_;
}

size_t AddonHost::Running() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return runs_.size();
}

bool AddonHost::RunClipAction(const std::string& id, const std::string& action, const std::wstring& clip,
                              std::string& error) {
    // The id is reserved in starting_ under the lock; the launch (a hash, a CreateProcess, a clip
    // on a slow drive) runs outside it, so exits and Running() never wait behind it.
    std::optional<InstalledAddon> addon;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) {
            error = "Ombra is closing";
            return false;
        }
        for (const InstalledAddon& a : installed_)
            if (a.manifest.id == id) addon = a;
        if (!addon) {
            error = "that add-on isn't installed";
            return false;
        }
        const AddonManifest& m = addon->manifest;
        if (!HasTrigger(m.triggers, AddonTrigger::kClipAction) ||
            std::none_of(m.clip_actions.begin(), m.clip_actions.end(),
                         [&](const AddonClipAction& a) { return a.id == action; })) {
            error = "that add-on has no such clip action";
            return false;
        }
        if (std::find(starting_.begin(), starting_.end(), id) != starting_.end() ||
            std::any_of(runs_.begin(), runs_.end(), [&](const std::unique_ptr<Run>& r) { return r->id == id; })) {
            error = "this add-on is already running";
            return false;
        }
        if (runs_.size() + starting_.size() >= kMaxRunningAddons) {
            error = "too many add-ons are running; try again when one finishes";
            return false;
        }
        starting_.push_back(id);
    }
    // Every return below drops the reservation; a started run is in runs_ by then (Stop waits for
    // starting_ to empty, so it sees the run).
    struct Reserved {
        AddonHost*         host;
        const std::string& id;
        ~Reserved() {
            std::lock_guard<std::mutex> lock(host->mutex_);
            host->starting_.erase(std::find(host->starting_.begin(), host->starting_.end(), id));
            host->ended_.notify_all();
        }
    } reserved{this, id};
    const AddonManifest& m = addon->manifest;

    const DWORD attrs = GetFileAttributesW(clip.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        error = "that clip can't be found";
        return false;
    }

    std::optional<AddonApproval> approval;
    for (AddonApproval& a : LoadAddonApprovals())
        if (a.id == id) approval = std::move(a);
    if (const char* problem = AddonApprovalProblem(m, approval ? &*approval : nullptr)) {
        error = problem;
        Log::Info("addons: %s not started: %s", id.c_str(), problem);
        return false;
    }

    std::optional<AddonProcess> process = LaunchAddon(*addon, approval->entry_sha256, error);
    if (!process) return false;

    auto run     = std::make_unique<Run>();
    run->host    = this;
    run->id      = id;
    run->process = std::move(*process);
    run->wait    = CreateThreadpoolWait(&AddonHost::OnProcessExit, run.get(), nullptr);
    if (!run->wait) {
        error = "couldn't start the add-on";
        return false;  // `run` closes the job, which ends the process
    }

    PipeCaller caller;
    caller.app          = m.name;
    caller.pid          = run->process.pid();
    caller.exe          = addon->entry_path;
    caller.addon        = id;
    caller.addon_scopes = m.scopes;
    caller.addon_run    = JsonValue::MakeObject();
    caller.addon_run.Set("trigger", JsonValue::MakeStr("clip_action"));
    caller.addon_run.Set("action", JsonValue::MakeStr(action));
    caller.addon_run.Set("path", JsonValue::MakeStr(NarrowUtf8(clip)));
    if (!serve_(run->process.TakePipe(), std::move(caller))) {
        error = "Ombra couldn't talk to the add-on";
        CloseThreadpoolWait(run->wait);
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);  // before the wait: its callback looks the run up
    SetThreadpoolWait(run->wait, run->process.process(), nullptr);
    runs_.push_back(std::move(run));
    return true;
}

void CALLBACK AddonHost::OnProcessExit(PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
    Run* run = static_cast<Run*>(context);
    run->host->Exited(run);
}

void AddonHost::Exited(Run* run) {
    std::unique_ptr<Run> owned;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = std::find_if(runs_.begin(), runs_.end(),
                                     [&](const std::unique_ptr<Run>& r) { return r.get() == run; });
        if (it == runs_.end()) return;  // Stop took it, and ends it
        owned = std::move(*it);
        runs_.erase(it);
        ++ending_;
    }
    // Stop waits for this: past here the run is no longer in runs_, but `this` is still used.
    struct Done {
        AddonHost* host;
        ~Done() {
            std::lock_guard<std::mutex> lock(host->mutex_);
            if (--host->ending_ == 0) host->ended_.notify_all();
        }
    } done{this};
    AddonRunEnd end;
    GetExitCodeProcess(owned->process.process(), &end.exit_code);
    end.crashed = AddonExitIsCrash(end.exit_code);
    if (end.crashed) {
        end.disabled = Strike(owned->id);
        Log::Warn("addons: %s crashed (0x%08lX)%s", owned->id.c_str(), end.exit_code,
                  end.disabled ? ": turned off until it's allowed again" : "");
    } else if (end.exit_code != 0) {
        Log::Info("addons: %s failed (exit %lu)", owned->id.c_str(), end.exit_code);
    } else {
        Log::Info("addons: %s finished", owned->id.c_str());
    }
    // From its own callback, the wait is freed once this returns. Closing the job ends anything
    // the add-on left running, which may hold its end of the connection open.
    CloseThreadpoolWait(owned->wait);
    owned->process.Close();
    if (on_end_) on_end_(owned->id, end);
}

bool AddonHost::Strike(const std::string& id) {
    {
        std::lock_guard<std::mutex>   lock(mutex_);
        std::deque<ULONGLONG>&        times = strikes_[id];
        const ULONGLONG               now   = GetTickCount64();
        while (!times.empty() && now - times.front() > kAddonStrikeWindowMs) times.pop_front();
        times.push_back(now);
        if (times.size() < static_cast<size_t>(kAddonStrikes)) return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_approvals_mutex);
        std::vector<AddonApproval>  approvals = LoadLocked();
        for (AddonApproval& a : approvals)
            if (a.id == id) a.disabled = true;
        if (!SaveLocked(approvals)) {
            Log::Warn("addons: %s couldn't be turned off; its crashes still count", id.c_str());
            return false;
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    strikes_.erase(id);
    return true;
}

void AddonHost::Stop() {
    std::vector<std::unique_ptr<Run>> runs;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        stopped_ = true;
        // Exits already being reported, and launches under way (each ends in runs_ or not at all).
        ended_.wait(lock, [&] { return ending_ == 0 && starting_.empty(); });
        runs = std::move(runs_);
        runs_.clear();
    }
    // Not under mutex_: a callback already running waits on it, then finds its run gone.
    for (std::unique_ptr<Run>& run : runs) {
        SetThreadpoolWait(run->wait, nullptr, nullptr);
        WaitForThreadpoolWaitCallbacks(run->wait, TRUE);
        CloseThreadpoolWait(run->wait);
        run->process.Close();
        Log::Info("addons: ended %s", run->id.c_str());
    }
}

}  // namespace ombra
