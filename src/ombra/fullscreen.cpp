#include "ombra/fullscreen.h"

#include "ombra/log.h"

#include <winternl.h>
#include <d3dkmthk.h>

#include <atomic>
#include <vector>

namespace ombra {

namespace {

constexpr const wchar_t* kToken = L"DISABLEDXMAXIMIZEDWINDOWEDMODE";

std::vector<std::wstring> Tokens(const std::wstring& layers) {
    std::vector<std::wstring> out;
    size_t at = 0;
    while ((at = layers.find_first_not_of(L" \t", at)) != std::wstring::npos) {
        const size_t end = layers.find_first_of(L" \t", at);
        out.push_back(layers.substr(at, end == std::wstring::npos ? end : end - at));
        if (end == std::wstring::npos) break;
        at = end;
    }
    return out;
}

bool IsToken(const std::wstring& t) { return _wcsicmp(t.c_str(), kToken) == 0; }

// Empty when there is no such value.
std::wstring ReadLayers(HKEY hive, const wchar_t* key, const std::wstring& exe_path, DWORD view) {
    DWORD bytes = 0;
    const DWORD flags = RRF_RT_REG_SZ | view;
    if (RegGetValueW(hive, key, exe_path.c_str(), flags, nullptr, nullptr, &bytes) != ERROR_SUCCESS) return {};
    std::wstring value(bytes / sizeof(wchar_t) + 1, L'\0');
    bytes = static_cast<DWORD>(value.size() * sizeof(wchar_t));
    if (RegGetValueW(hive, key, exe_path.c_str(), flags, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

}  // namespace

bool HasNoFullscreenOptimizations(const std::wstring& layers) {
    for (const std::wstring& t : Tokens(layers))
        if (IsToken(t)) return true;
    return false;
}

std::wstring WithoutNoFullscreenOptimizations(const std::wstring& layers) {
    std::wstring out;
    bool         setting = false;  // something besides "~" and the like
    for (const std::wstring& t : Tokens(layers)) {
        if (IsToken(t)) continue;
        if (!out.empty()) out += L' ';
        out += t;
        if (t.size() > 1) setting = true;
    }
    return setting ? out : std::wstring();
}

const char* FullscreenFlagName(FullscreenFlag flag) {
    switch (flag) {
        case FullscreenFlag::User:    return "user";
        case FullscreenFlag::Machine: return "machine";
        case FullscreenFlag::None:    break;
    }
    return "none";
}

FullscreenFlag ReadFullscreenFlag(const std::wstring& exe_path, const CompatLayerKeys& keys) {
    if (exe_path.empty()) return FullscreenFlag::None;  // "" would read the key's default value
    for (const DWORD view : {RRF_SUBKEY_WOW6464KEY, RRF_SUBKEY_WOW6432KEY})
        if (HasNoFullscreenOptimizations(ReadLayers(keys.machine_hive, keys.machine, exe_path, view)))
            return FullscreenFlag::Machine;
    return HasNoFullscreenOptimizations(ReadLayers(keys.user_hive, keys.user, exe_path, 0)) ? FullscreenFlag::User
                                                                                           : FullscreenFlag::None;
}

bool ClearUserFullscreenFlag(const std::wstring& exe_path, const CompatLayerKeys& keys) {
    if (exe_path.empty()) return false;
    const std::wstring before = ReadLayers(keys.user_hive, keys.user, exe_path, 0);
    if (!HasNoFullscreenOptimizations(before)) return true;
    const std::wstring after = WithoutNoFullscreenOptimizations(before);

    HKEY key = nullptr;
    LSTATUS st = RegOpenKeyExW(keys.user_hive, keys.user, 0, KEY_SET_VALUE, &key);
    if (st == ERROR_SUCCESS) {
        st = after.empty() ? RegDeleteValueW(key, exe_path.c_str())
                           : RegSetValueExW(key, exe_path.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(after.c_str()),
                                            static_cast<DWORD>((after.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
    }
    if (st != ERROR_SUCCESS) {
        Log::Warn("fullscreen  couldn't untick \"Disable fullscreen optimizations\" (err=%ld)", st);
        return false;
    }
    Log::InfoW(L"fullscreen  unticked \"Disable fullscreen optimizations\" for %s  «%s» -> «%s»", exe_path.c_str(),
               before.c_str(), after.c_str());
    return true;
}

bool AnyDisplayOwnedExclusively() { return D3DKMTCheckExclusiveOwnership() != FALSE; }

bool OwnsDisplayExclusively(uint64_t window) {
    if (!window || !AnyDisplayOwnedExclusively()) return false;
    const HWND hwnd = reinterpret_cast<HWND>(window);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    HANDLE process = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    const DWORD open_error = process ? 0 : GetLastError();
    D3DKMT_QUERYVIDPNEXCLUSIVEOWNERSHIP q{};
    q.hProcess = process;
    q.hWindow  = hwnd;
    const NTSTATUS st = process ? D3DKMTQueryVidPnExclusiveOwnership(&q) : -1;
    if (process) CloseHandle(process);
    // No answer counts as not exclusive. Said once per program, or a refusal would look like a no.
    static std::atomic<DWORD> refused_by{0};
    if (st < 0 && refused_by.exchange(pid) != pid)
        Log::Warn("fullscreen  can't tell whether pid %lu owns its display (open err=%lu, query 0x%08lx)", pid, open_error,
                  static_cast<unsigned long>(st));
    return st >= 0 && (q.OwnerType == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE ||
                       q.OwnerType == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVEGDI);
}

DWORD StepExclusive(ExclusiveState& state, DWORD game_pid, bool exclusive, bool minimized) {
    constexpr int kLooks = 2;  // a mode change passes through either answer
    if (game_pid == 0 || (state.pid != 0 && state.pid != game_pid)) state = {};
    if (game_pid == 0) return 0;
    if (exclusive) {
        state.clear = 0;
        if (state.pending == game_pid) state.pid = game_pid;
        state.pending = game_pid;
        return state.pid;
    }
    state.pending = 0;
    if (state.pid != 0 && !minimized && ++state.clear >= kLooks) state = {};
    return state.pid;
}

}  // namespace ombra
