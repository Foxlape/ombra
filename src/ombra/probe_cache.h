// Keeps a passed encoder probe (amf_probe.h, qsv_probe.h) so later starts skip it: a probe that
// passed for this GPU, driver and Ombra build answers the same way again, and a PC busy starting up
// can run out of a probe's deadline (an Intel UHD once took ~3.4 s to reach its first encoder open).
// Only passes are kept, as the child's own report lines, so a kept answer goes through the same
// parser as a fresh one. File: data_dir\encoder_probes.txt, one line per GPU and probe.
#pragma once

#include <windows.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ombra {

// A GPU as a kept probe knows it. LUIDs change at every boot and when a driver restarts, so the
// key is what doesn't: vendor, device, subsystem, revision and user-mode driver version.
struct ProbeGpu {
    LUID        luid{};
    std::string id;  // "8086:9bc4:00000000:05 31.0.101.2140"
};

struct KeptProbe {
    std::string              probe;  // "amf", "qsv"
    std::string              build;  // ProbeBuildTag()
    std::string              gpu;    // ProbeGpu::id
    std::vector<std::string> lines;  // the child's lines for that GPU, "adapter=*" for its LUID
};

// Pure, for tests.
std::vector<KeptProbe> ParseKeptProbes(const std::string& text);
std::string            FormatKeptProbes(const std::vector<KeptProbe>& kept);
// The child's report rebuilt from kept passes with today's LUIDs, if every one of `gpus` has a pass
// for `probe` in `build`. nullopt otherwise, or when two GPUs look the same (which LUID is whose?).
std::optional<std::string> KeptProbeReport(const std::vector<KeptProbe>& kept, std::string_view probe,
                                           std::string_view build, const std::vector<ProbeGpu>& gpus);
// `kept` with `probe`'s passes for `gpus` replaced by `passed` (a LUID and the child's lines for it,
// "adapter=<hex>" first), and any other build's entries dropped.
using ProbePass = std::pair<LUID, std::vector<std::string>>;
std::vector<KeptProbe> KeepProbePasses(std::vector<KeptProbe> kept, std::string_view probe, std::string_view build,
                                       const std::vector<ProbeGpu>& gpus, const std::vector<ProbePass>& passed);

// This build: version, commit and the executable's write time, so a rebuilt dev binary probes again.
std::string ProbeBuildTag();
// The hardware adapters of one vendor, by DXGI. Asks only that vendor's adapters for a driver version.
std::vector<ProbeGpu> ProbeGpus(UINT vendor);
// The file. A missing or unreadable one is empty; a failed save is logged, never fatal.
std::vector<KeptProbe> LoadKeptProbes();
void                   SaveKeptProbes(const std::vector<KeptProbe>& kept);

// Parent side, for both probes: the kept report when `use_kept` and every GPU has one, else nullopt.
std::optional<std::string> KeptProbeFor(std::string_view probe, const std::vector<ProbeGpu>& gpus, bool use_kept);
// Stores the passes of a probe that ran to a clean report.
void KeepPassedProbe(std::string_view probe, const std::vector<ProbeGpu>& gpus, const std::vector<ProbePass>& passed);

}  // namespace ombra
