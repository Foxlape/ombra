// Runs this executable again as a short-lived child (`ombra.exe <verb>`) and reads what it prints.
// For work the engine must survive or must not load: a graphics driver's encoder that may hang or
// crash (amf_probe.h, qsv_probe.h), the network (http.h).
#pragma once

#include <windows.h>

#include <string>

namespace ombra {

struct ChildRun {
    std::string output;             // stdout and stderr, capped at 256 KB; what came before a kill too
    std::string error;              // why the child never ran; empty when it did
    bool        timed_out = false;  // ended by us
    bool        stopped   = false;  // likewise, for `stop`
    DWORD       exit_code = 0;
    DWORD       elapsed_ms = 0;
};

// Hidden, and blocks until the child exits, `timeout_ms` passes or `stop` (may be null) is signalled.
// `priority_class`: 0 is this process's own, else a CreateProcess one. The child inherits the
// environment (OMBRA_HOME) and no handle but its output.
ChildRun RunThisExe(const std::wstring& args, HANDLE stop, DWORD timeout_ms, DWORD priority_class = 0);

// The child's side. Writes one line to stdout at once, so it survives a crash or kill right after.
void WriteChildLine(const std::string& line);
// Writes `line` and ends this process with exit code 1 unless it has exited within `timeout_ms`.
void EndChildAfter(DWORD timeout_ms, std::string line);

}  // namespace ombra
