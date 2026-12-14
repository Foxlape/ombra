#include "ombra/child_process.h"

#include "ombra/util.h"

#include <cstdint>
#include <cstdio>
#include <thread>
#include <utility>
#include <vector>

namespace ombra {

ChildRun RunThisExe(const std::wstring& args, HANDLE stop, DWORD timeout_ms, DWORD priority_class) {
    ChildRun    run;
    const DWORD started = GetTickCount();
    wchar_t     exe[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
        run.error = "GetModuleFileNameW failed";
        return run;
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE              read_end = nullptr, write_end = nullptr;
    if (!CreatePipe(&read_end, &write_end, &sa, 1 << 16)) {
        run.error = "CreatePipe failed";
        return run;
    }
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    // Hand the child exactly one handle, its output, not whatever else happens to be inheritable.
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<uint8_t> attr_buf(attr_size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size);
    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &write_end, sizeof(write_end),
                              nullptr, nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb         = sizeof(si);
    si.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = write_end;
    si.StartupInfo.hStdError  = write_end;
    si.lpAttributeList        = attrs;
    std::wstring        cmd   = L"\"" + std::wstring(exe) + L"\" " + args;
    PROCESS_INFORMATION pi{};
    const BOOL created = CreateProcessW(exe, cmd.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | priority_class, nullptr,
                                        nullptr, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(attrs);
    CloseHandle(write_end);
    if (!created) {
        CloseHandle(read_end);
        run.error = "couldn't start ombra.exe " + NarrowUtf8(args.substr(0, args.find(L' ')));
        return run;
    }
    // Read while the child runs: its output can pass the pipe's buffer, and a child blocked on a
    // full pipe would never exit. The read ends when the child's end closes (it exited or was
    // terminated); the output is capped, past which the rest is drained and dropped.
    std::thread reader([&] {
        for (;;) {
            char  buf[4096];
            DWORD got = 0;
            if (!ReadFile(read_end, buf, sizeof(buf), &got, nullptr) || got == 0) break;
            if (run.output.size() < (256u << 10)) run.output.append(buf, got);
        }
    });
    HANDLE      waits[2] = {pi.hProcess, stop};
    const DWORD w        = WaitForMultipleObjects(stop ? 2 : 1, waits, FALSE, timeout_ms);
    if (w != WAIT_OBJECT_0) {
        run.stopped   = w == WAIT_OBJECT_0 + 1;
        run.timed_out = !run.stopped;
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    GetExitCodeProcess(pi.hProcess, &run.exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    reader.join();
    CloseHandle(read_end);
    run.elapsed_ms = GetTickCount() - started;
    return run;
}

void WriteChildLine(const std::string& line) {
    const std::string text = line + "\n";
    HANDLE            out  = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) {
        // Typed in a terminal: main.cpp pointed the C runtime's stdout at it, not this handle.
        std::fputs(text.c_str(), stdout);
        std::fflush(stdout);
        return;
    }
    DWORD written = 0;
    WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

void EndChildAfter(DWORD timeout_ms, std::string line) {
    std::thread([timeout_ms, line = std::move(line)] {
        Sleep(timeout_ms);
        WriteChildLine(line);
        TerminateProcess(GetCurrentProcess(), 1);
    }).detach();
}

}  // namespace ombra
