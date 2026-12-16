// Hotkey backends.
//
// RegisterHotKey is preferred: it costs nothing until a key is pressed, never misses a short tap,
// and a delivered WM_HOTKEY counts as this process's input, so the engine may hand the foreground
// to the overlay (tray.cpp's AllowSetForegroundWindow). A posted WM_HOTKEY from the poll thread
// carries no such right, and the overlay then has to borrow the foreground, which a fullscreen
// game minimizing mid-borrow can leave with no window at all. What fails loudly is a combo another
// process already holds: Alt+F10 is ShadowPlay's save hotkey, Alt+Z the NVIDIA overlay's, and two
// processes can't RegisterHotKey the same combo.
//
// config's hotkeys.backend picks the policy:
//   auto            - the default. RegisterHotKey first; a registration failure (including
//                      ERROR_HOTKEY_ALREADY_REGISTERED) falls that one binding back to polling,
//                      not the whole process to a fatal exit. Not to the LL hook: that puts this
//                      process's pump thread in the path of every keystroke the game receives.
//                      A registered binding is also polled while a game is focused
//                      (SetForegroundGame): a game can let RegisterHotKey succeed and still keep
//                      WM_HOTKEY from arriving while it has the focus (League of Legends does;
//                      raw input's RIDEV_NOHOTKEYS has that effect), and nothing reports it. One
//                      press then yields a WM_HOTKEY, a polled one or both; PressPairing fires
//                      it once. Polling only while a game is focused keeps the thread idle
//                      elsewhere; polling for the whole time it is, rather than until the first
//                      delivered press, still covers a game that blocks only in some states.
//   register_hotkey - RegisterHotKey only; a failure is reported to the caller, not silently
//                      downgraded. Explicit user choice, fail loudly.
//   ll_hook         - the LL hook only, skipping RegisterHotKey entirely.
//   poll            - neither of the above: a dedicated thread polls GetAsyncKeyState for each
//                      bound key (same mechanism OBS uses — libobs/obs-windows.c's vk_down(),
//                      polled by a generic hotkey thread — rather than RegisterHotKey's
//                      window-message delivery or WH_KEYBOARD_LL's hook callback). A plain state
//                      query claims no combo and installs no hook/message registration, so a game
//                      that keeps WM_HOTKEY from arriving can't intercept it. It costs a dedicated thread (at
//                      most ~0.4% of one core, measured), a tap shorter than a poll interval can be
//                      missed, and the overlay key loses the foreground right (above).
//
// Every binding's outcome is logged once at Register() time ("the log must say which
// path is live").
//
// THREADING: must be constructed and used from the thread that pumps messages (GetMessage).
// RegisterHotKey delivers WM_HOTKEY to the *registering* thread's queue; SetWindowsHookEx(
// WH_KEYBOARD_LL, ...)'s callback is dispatched by the OS through a hidden mechanism that also
// requires the installing thread to pump messages. The poll thread only reads keys and posts
// WM_HOTKEY. So every action runs on wmain's pump thread, whichever backend fired it: actions touch
// state only that thread owns (the tray's UI process handle), and must stay cheap (see below).
//
// HOOK PROC DISCIPLINE, same as controller.h's OnForegroundChanged: Windows silently unhooks a
// WH_KEYBOARD_LL callback that runs long enough to exceed LowLevelHooksTimeout, and a silently
// unhooked callback is indistinguishable from an idle one — the hook proc only latches modifier
// state and calls the bound action, and every action registered here must itself return quickly
// (spawn a thread for real work, as OnHotkey already does for saves). CallNextHookEx is always
// called, never swallowed: a recorder eating keystrokes out from under a game is worse than a
// hotkey firing in both this process and whatever else is also bound to it.
#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ombra {

enum class HotkeyPolicy { kAuto, kRegisterHotKey, kLowLevelHook, kPolling };

// One press of a registered binding that is also polled can be reported twice: by WM_HOTKEY and by
// the poll thread. Each report that fires absorbs one report of the other kind from the same press,
// so the press runs once whichever arrives first or alone. Times are the messages' GetTickCount
// stamps (MSG.time): when WM_HOTKEY was posted and when the poll saw the press. The poll trails
// WM_HOTKEY by up to kPollLagMs (one 15 ms interval plus a late wake-up under a busy game); it can
// lead only by the instant between the system updating the key state and posting WM_HOTKEY, so
// kPollLeadMs is short, and a polled press doesn't swallow a separate delivered one just after it.
// Pump thread only.
class PressPairing {
public:
    static constexpr int32_t kPollLagMs  = 500;
    static constexpr int32_t kPollLeadMs = 50;
    bool Delivered(DWORD time) {  // true: fire
        if (polled_ && SamePress(*polled_, time)) return polled_.reset(), false;
        delivered_ = time;
        return true;
    }
    bool Polled(DWORD time) {
        if (delivered_ && SamePress(time, *delivered_)) return delivered_.reset(), false;
        polled_ = time;
        return true;
    }

private:
    static bool SamePress(DWORD polled, DWORD delivered) {
        const int32_t lag = static_cast<int32_t>(polled - delivered);  // wraps with GetTickCount
        return lag >= -kPollLeadMs && lag <= kPollLagMs;
    }
    std::optional<DWORD> delivered_;  // the last WM_HOTKEY that fired and nothing absorbed yet
    std::optional<DWORD> polled_;
};

struct HotkeyBinding {
    std::string           name;  // for logging, e.g. "hotkeys.save_replay"
    UINT                   mods = 0;  // MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN — no MOD_NOREPEAT
    UINT                   vk   = 0;
    std::function<void()>  action;  // must return quickly — see the header comment
};

class HotkeyManager {
public:
    explicit HotkeyManager(HotkeyPolicy policy) : policy_(policy) {}

    // Only between UnregisterAll() and the next Register(): bindings keep the backend they got.
    void SetPolicy(HotkeyPolicy policy) { policy_ = policy; }
    HotkeyPolicy Policy() const { return policy_; }
    // The window RegisterHotKey delivers to; null means the thread's queue. A window message survives
    // a modal loop (the tray menu's TrackPopupMenu), where a thread message is lost. Set it before the
    // first Register(): UnregisterHotKey needs the same window.
    void SetTargetWindow(HWND hwnd) { target_ = hwnd; }
    ~HotkeyManager();

    HotkeyManager(const HotkeyManager&)            = delete;
    HotkeyManager& operator=(const HotkeyManager&) = delete;

    struct RegisterResult {
        bool ok           = false;
        bool via_ll_hook  = false;  // which backend actually ended up live
        bool via_polling  = false;
    };

    // `id` must be unique per instance, > 0 — used as RegisterHotKey's id and WM_HOTKEY's wParam
    // (the LL-hook path doesn't need it, but shares the field so callers have one id space).
    RegisterResult Register(int id, HotkeyBinding binding);

    // Call from the pump loop on every WM_HOTKEY, with the message's lParam and time (MSG.time, or
    // GetMessageTime() in a window procedure). A polled press is posted with lParam 0; a real
    // WM_HOTKEY's never is (its HIWORD is the vk).
    void DispatchWmHotkey(WPARAM id, LPARAM lparam, DWORD time);

    // Any thread. The focused game's name, empty when the focus isn't on a game. Under auto,
    // registered bindings are polled too while it's set (the header comment). Kept across rebinds.
    void SetForegroundGame(const std::wstring& name);

    void UnregisterAll();

    // Replaces GetAsyncKeyState for this process; null restores it. Tests only.
    using KeyStateFn = SHORT (*)(int vk);
    static void SetKeyStateForTest(KeyStateFn fn);

private:
    struct RegisteredHotkey {
        int            id = 0;
        HotkeyBinding  binding;
        bool           via_ll_hook    = false;
        bool           via_polling    = false;
        bool           shadowed       = false;  // registered, and polled while a game is focused (auto)
        bool           pressed        = false;  // LL-hook/polling paths' own no-repeat edge tracking
        PressPairing   pairing;                 // shadowed only; pump thread
    };

    bool EnsureHookInstalled();
    static LRESULT CALLBACK LowLevelKeyboardProc(int code, WPARAM wparam, LPARAM lparam);
    void OnLowLevelKeyEvent(UINT vk, bool down);

    bool EnsurePollingStarted();
    RegisterResult RegisterPolled(int id, HotkeyBinding binding);
    void PollLoop();

    HotkeyPolicy                  policy_;
    HWND                          target_ = nullptr;
    std::vector<RegisteredHotkey> bindings_;
    std::mutex                    bindings_mutex_;  // guards bindings_ against the poll thread
    HHOOK                         ll_hook_ = nullptr;
    std::thread                   poll_thread_;
    DWORD                         pump_thread_ = 0;  // where a polled press goes without a window
    std::atomic<bool>             poll_stop_{false};
    // Under bindings_mutex_. The poll thread sleeps on poll_cv_ while it has nothing to poll;
    // poll_generation_ counts what can change that (bindings, the game, stop).
    std::condition_variable       poll_cv_;
    uint64_t                      poll_generation_ = 0;
    std::wstring                  foreground_game_;
    std::set<std::wstring>        undelivered_logged_;  // pump thread: games already logged

    // SetWindowsHookEx's callback carries no user-data parameter, and there is only ever one
    // HotkeyManager per process — same reasoning as controller.h's self_for_hook_.
    static HotkeyManager* s_active_for_hook_;
};

// "auto|register_hotkey|ll_hook|poll" (config's hotkeys.backend). Unknown -> kAuto, *known = false.
HotkeyPolicy ParseHotkeyPolicy(const std::string& name, bool* known = nullptr);
const char*  HotkeyPolicyName(HotkeyPolicy policy);

// One engine action a hotkey triggers.
struct HotkeyActionSpec {
    int                   id = 0;        // > 0, unique; RegisterHotKey's id
    std::string           key;           // config key, "hotkeys.save_replay"
    std::string           default_spec;  // used when the configured spec doesn't parse
    std::function<void()> action;
};

struct HotkeyBindingStatus {
    std::string key;
    std::string spec;     // what's actually bound (the default if the configured one didn't parse)
    bool        ok = false;
    std::string backend;  // "register_hotkey" | "ll_hook" | "poll"; empty when not registered
};

struct HotkeyStatus {
    std::string                      policy;
    bool                             suspended = false;
    std::vector<HotkeyBindingStatus> bindings;  // empty while suspended
};

// Owns the engine's hotkeys for its whole run, so Settings can change them live. Registration only
// ever happens on the pump thread (RegisterHotKey binds to the calling thread's queue; the LL hook
// needs that thread's loop), so other threads only record what they want and post a bare notify
// to the engine window; ApplyPending() on the pump thread reads the latest request. A burst of
// requests coalesces, and nothing heap-allocated rides in a message that could be dropped.
//
// Suspend exists for Settings' capture control: while it listens for a new combo, the live ones
// must neither fire nor be swallowed by RegisterHotKey before the overlay sees them. It is a lease:
// it lapses kSuspendLeaseMs after the last RequestSuspend(true) unless renewed, so an overlay
// that crashes mid-capture can't leave Alt+Z dead.
class HotkeyRegistry {
public:
    static constexpr UINT     kNotifyMessage   = WM_APP + 20;
    static constexpr UINT_PTR kLeaseTimerId    = 0x484B;  // 'HK'
    static constexpr DWORD    kSuspendLeaseMs  = 10000;

    explicit HotkeyRegistry(std::vector<HotkeyActionSpec> actions,
                            HotkeyPolicy initial_policy = HotkeyPolicy::kAuto);
    ~HotkeyRegistry();

    HotkeyRegistry(const HotkeyRegistry&)            = delete;
    HotkeyRegistry& operator=(const HotkeyRegistry&) = delete;

    // Pump thread, before the first ApplyPending(). Null (test modes, tests) means requests are
    // applied only when the caller calls ApplyPending() itself. The window also receives WM_HOTKEY.
    void SetNotifyWindow(HWND hwnd) {
        hwnd_.store(hwnd);
        manager_.SetTargetWindow(hwnd);
    }
    void SetSuspendLeaseMsForTest(DWORD ms) { suspend_lease_ms_ = ms; }

    // Any thread. `specs` maps config key -> spec; missing keys keep their current spec.
    void RequestBindings(HotkeyPolicy policy, const std::map<std::string, std::string>& specs);
    void RequestSuspend(bool suspend);
    HotkeyStatus Status() const;

    // Pump thread only.
    void ApplyPending();
    bool HandleWindowMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    void DispatchWmHotkey(WPARAM id, LPARAM lparam, DWORD time) { manager_.DispatchWmHotkey(id, lparam, time); }
    // Any thread (HotkeyManager::SetForegroundGame).
    void SetForegroundGame(const std::wstring& name) { manager_.SetForegroundGame(name); }
    void Shutdown();

private:
    struct Wanted {
        HotkeyPolicy                       policy = HotkeyPolicy::kAuto;
        std::map<std::string, std::string> specs;
        bool operator==(const Wanted&) const = default;
    };

    void Notify();

    std::vector<HotkeyActionSpec> actions_;
    HotkeyManager                 manager_;
    std::atomic<HWND>             hwnd_{nullptr};

    mutable std::mutex request_mutex_;  // guards wanted_, suspend_until_
    Wanted             wanted_;
    ULONGLONG          suspend_until_ = 0;  // GetTickCount64; 0 = not suspended
    DWORD              suspend_lease_ms_ = kSuspendLeaseMs;

    // Pump thread only.
    bool   applied_once_      = false;
    bool   applied_suspended_ = false;
    Wanted applied_;

    mutable std::mutex status_mutex_;
    HotkeyStatus       status_;
};

}  // namespace ombra
