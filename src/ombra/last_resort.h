// Where a clip, recording or screenshot goes when the output folder and FallbackClipsDir (paths.h)
// both refuse it: the product's folder at the root of a drive. Apart from paths.cpp, which the CLI
// links without the log.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ombra {

struct FolderCheck;  // util.h

// Why the output folder refused a file, as a toast can say it. kBlocked: Windows said no (access
// denied, Controlled folder access) or gave an error none of the others explains.
enum class FolderRefusal : uint8_t { kBlocked, kFull, kMissing, kReadOnly };
FolderRefusal RefusalOf(const FolderCheck& check);

// The folder a file went to, empty when no last resort was needed, and why the output folder
// didn't take it.
struct LastResort {
    std::wstring  folder;
    FolderRefusal reason = FolderRefusal::kBlocked;
};

// The product's folder at the root of each fixed drive with `bytes` free, most room first (inside
// OMBRA_HOME for an isolated instance).
std::vector<std::wstring> LastResortClipsDirs(uint64_t bytes);

// The last-resort folders that have taken a clip, kept in data_dir so the Clips screen lists them
// without looking through the drives.
void RememberLastResortDir(const std::wstring& dir);
std::vector<std::wstring> UsedLastResortDirs();

}  // namespace ombra
