#include "ombra/probe_cache.h"

#include "ombra/encode_target.h"
#include "ombra/log.h"
#include "ombra/paths.h"
#include "ombra/version.h"

#include <dxgi.h>

#include <winrt/base.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace ombra {

namespace {

constexpr char        kAdapterKey[] = "adapter=";
constexpr size_t      kAdapterKeyLen = sizeof(kAdapterKey) - 1;
constexpr wchar_t     kFileName[]   = L"encoder_probes.txt";

// Keepable: a known id (ProbeGpus leaves it empty without a driver version) that no other GPU shares.
bool Unique(const std::vector<ProbeGpu>& gpus, const std::string& id) {
    return !id.empty() && std::count_if(gpus.begin(), gpus.end(), [&](const ProbeGpu& g) { return g.id == id; }) == 1;
}

std::wstring KeptPath() {
    const std::wstring& dir = Instance().data_dir;
    return dir.empty() ? std::wstring() : dir + L"\\" + kFileName;
}

}  // namespace

std::vector<KeptProbe> ParseKeptProbes(const std::string& text) {
    std::vector<KeptProbe> kept;
    std::istringstream     in(text);
    std::string            line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> fields;
        std::istringstream       parts(line);
        for (std::string f; std::getline(parts, f, '\t');) fields.push_back(f);
        if (fields.size() < 4 || fields[0].empty() || fields[1].empty() || fields[2].empty()) continue;
        kept.push_back({fields[0], fields[1], fields[2], {fields.begin() + 3, fields.end()}});
    }
    return kept;
}

std::string FormatKeptProbes(const std::vector<KeptProbe>& kept) {
    std::string text;
    for (const KeptProbe& k : kept) {
        text += k.probe + "\t" + k.build + "\t" + k.gpu;
        for (const std::string& l : k.lines) text += "\t" + l;
        text += "\n";
    }
    return text;
}

std::optional<std::string> KeptProbeReport(const std::vector<KeptProbe>& kept, std::string_view probe,
                                           std::string_view build, const std::vector<ProbeGpu>& gpus) {
    if (gpus.empty()) return std::nullopt;
    std::string report;
    for (const ProbeGpu& g : gpus) {
        if (!Unique(gpus, g.id)) return std::nullopt;
        const auto k = std::find_if(kept.begin(), kept.end(), [&](const KeptProbe& e) {
            return e.probe == probe && e.build == build && e.gpu == g.id;
        });
        if (k == kept.end()) return std::nullopt;
        char luid[20];
        std::snprintf(luid, sizeof(luid), "%016llx", static_cast<unsigned long long>(LuidToU64(g.luid)));
        for (const std::string& l : k->lines)
            report += (l.rfind(std::string(kAdapterKey) + "*", 0) == 0 ? kAdapterKey + std::string(luid) + l.substr(kAdapterKeyLen + 1) : l) + "\n";
    }
    return report;
}

std::vector<KeptProbe> KeepProbePasses(std::vector<KeptProbe> kept, std::string_view probe, std::string_view build,
                                       const std::vector<ProbeGpu>& gpus, const std::vector<ProbePass>& passed) {
    std::erase_if(kept, [&](const KeptProbe& k) {
        if (k.build != build) return true;
        if (k.probe != probe) return false;
        return std::any_of(gpus.begin(), gpus.end(), [&](const ProbeGpu& g) { return g.id == k.gpu; });
    });
    for (const auto& [luid, lines] : passed) {
        const auto g = std::find_if(gpus.begin(), gpus.end(), [&](const ProbeGpu& e) { return SameLuid(e.luid, luid); });
        if (g == gpus.end() || !Unique(gpus, g->id)) continue;
        KeptProbe k{std::string(probe), std::string(build), g->id, {}};
        bool      clean = true;
        for (const std::string& l : lines) {
            if (l.find_first_of("\t\r\n") != std::string::npos) clean = false;
            if (l.rfind(kAdapterKey, 0) == 0) {
                const size_t end = l.find(' ', kAdapterKeyLen);
                k.lines.push_back(kAdapterKey + std::string("*") + (end == std::string::npos ? "" : l.substr(end)));
            } else {
                k.lines.push_back(l);
            }
        }
        if (clean && !k.lines.empty()) kept.push_back(std::move(k));
    }
    return kept;
}

std::string ProbeBuildTag() {
    std::string tag = std::string(AppVersion()) + "+" + BuildCommit();
    wchar_t     exe[MAX_PATH]{};
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) && GetFileAttributesExW(exe, GetFileExInfoStandard, &attrs)) {
        char written[24];
        std::snprintf(written, sizeof(written), "+%08lx%08lx", attrs.ftLastWriteTime.dwHighDateTime,
                      attrs.ftLastWriteTime.dwLowDateTime);
        tag += written;
    }
    return tag;
}

std::vector<ProbeGpu> ProbeGpus(UINT vendor) {
    std::vector<ProbeGpu>         gpus;
    winrt::com_ptr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put())))) return gpus;
    for (UINT i = 0;; ++i) {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, adapter.put()) != S_OK) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || desc.VendorId != vendor || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            continue;
        // As gputopo reads it: the one interface CheckInterfaceSupport still answers for.
        // No driver version, no id: a driver update must never inherit the old driver's pass.
        LARGE_INTEGER umd{};
        char          id[96]{};
        if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
            std::snprintf(id, sizeof(id), "%04x:%04x:%08x:%02x %u.%u.%u.%u", desc.VendorId, desc.DeviceId,
                          desc.SubSysId, desc.Revision, HIWORD(umd.HighPart), LOWORD(umd.HighPart),
                          HIWORD(umd.LowPart), LOWORD(umd.LowPart));
        gpus.push_back({desc.AdapterLuid, id});
    }
    return gpus;
}

std::vector<KeptProbe> LoadKeptProbes() {
    const std::wstring path = KeptPath();
    if (path.empty()) return {};
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream text;
    text << in.rdbuf();
    return ParseKeptProbes(text.str());
}

void SaveKeptProbes(const std::vector<KeptProbe>& kept) {
    const std::wstring path = KeptPath();
    if (path.empty()) return;
    CreateDirectoryW(Instance().data_dir.c_str(), nullptr);
    // A temporary file renamed over the old one: an engine and an export starting together never
    // read half a file.
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << FormatKeptProbes(kept);
        if (!out.good()) {
            Log::Warn("encoder probes: couldn't write %ls", tmp.c_str());
            return;
        }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        Log::Warn("encoder probes: couldn't replace %ls (error %lu)", path.c_str(), GetLastError());
        DeleteFileW(tmp.c_str());
    }
}

std::optional<std::string> KeptProbeFor(std::string_view probe, const std::vector<ProbeGpu>& gpus, bool use_kept) {
    if (!use_kept) return std::nullopt;
    return KeptProbeReport(LoadKeptProbes(), probe, ProbeBuildTag(), gpus);
}

void KeepPassedProbe(std::string_view probe, const std::vector<ProbeGpu>& gpus, const std::vector<ProbePass>& passed) {
    const std::vector<KeptProbe> before = LoadKeptProbes();
    const std::vector<KeptProbe> after  = KeepProbePasses(before, probe, ProbeBuildTag(), gpus, passed);
    if (FormatKeptProbes(after) != FormatKeptProbes(before)) SaveKeptProbes(after);
}

}  // namespace ombra
