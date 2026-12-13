#include "ombra/last_resort.h"
#include "ombra/brand.h"
#include "ombra/log.h"
#include "ombra/paths.h"
#include "ombra/util.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <utility>

namespace ombra {

FolderRefusal RefusalOf(const FolderCheck& check) {
    if (check.refusal == "full") return FolderRefusal::kFull;
    switch (check.error) {
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL: return FolderRefusal::kFull;
        case ERROR_WRITE_PROTECT:    return FolderRefusal::kReadOnly;
        // The drive or share isn't there. Not ERROR_FILE_NOT_FOUND: a blocked folder can give it.
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_DRIVE:
        case ERROR_NOT_READY:
        case ERROR_BAD_NETPATH:
        case ERROR_BAD_NET_NAME:
        case ERROR_NO_SUCH_DEVICE:
        case ERROR_DEVICE_NOT_CONNECTED: return FolderRefusal::kMissing;
        default: return FolderRefusal::kBlocked;
    }
}

std::vector<std::wstring> LastResortClipsDirs(uint64_t bytes) {
    if (Instance().isolated) return {Instance().data_dir + L"\\last-resort-clips"};
    std::vector<std::pair<uint64_t, std::wstring>> drives;
    const DWORD mask = GetLogicalDrives();
    for (wchar_t c = L'A'; c <= L'Z'; ++c) {
        if (!(mask & (1u << (c - L'A')))) continue;
        const std::wstring root = std::wstring(1, c) + L":\\";
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
        ULARGE_INTEGER avail{};
        if (!GetDiskFreeSpaceExW(root.c_str(), &avail, nullptr, nullptr) || avail.QuadPart < bytes) continue;
        drives.emplace_back(avail.QuadPart, root + L"" OMBRA_PRODUCT_NAME);
    }
    std::stable_sort(drives.begin(), drives.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::wstring> dirs;
    for (auto& [room, dir] : drives) dirs.push_back(std::move(dir));
    return dirs;
}

namespace {
std::wstring ListPath() {
    const std::wstring& base = Instance().data_dir;
    return base.empty() ? std::wstring() : base + L"\\last_resort_folders.txt";
}
}  // namespace

void RememberLastResortDir(const std::wstring& dir) {
    static std::mutex mutex;  // each monitor's save runs on its own thread
    std::lock_guard<std::mutex> lock(mutex);
    const std::wstring path = ListPath();
    if (path.empty()) return;
    for (const std::wstring& known : UsedLastResortDirs())
        if (_wcsicmp(known.c_str(), dir.c_str()) == 0) return;
    std::ofstream out(path.c_str(), std::ios::binary | std::ios::app);
    out << NarrowUtf8(dir) << '\n';
    out.close();
    if (!out) Log::Warn("couldn't note \"%ls\" as a clip folder: the Clips screen won't list it", dir.c_str());
}

std::vector<std::wstring> UsedLastResortDirs() {
    std::vector<std::wstring> dirs;
    const std::wstring path = ListPath();
    if (path.empty()) return dirs;
    std::ifstream in(path.c_str(), std::ios::binary);
    for (std::string line; std::getline(in, line);)
        if (!line.empty()) dirs.push_back(WideFromUtf8(line));
    return dirs;
}

}  // namespace ombra
