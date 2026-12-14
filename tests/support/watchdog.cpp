#include "support/watchdog.h"

#include "support/test_env.h"

#include <doctest/doctest.h>

#include <windows.h>
#include <dbghelp.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace ombra::test {

namespace {

std::atomic<const doctest::TestCaseData*> g_test{nullptr};
std::atomic<unsigned long long>           g_started_ms{0};
unsigned long long                        g_override_ms = 0;
std::atomic<bool>                         g_fired{false};

// Excludes standby, which a tick count would add to whatever test was running.
unsigned long long AwakeMs() {
    unsigned long long t = 0;
    QueryUnbiasedInterruptTime(&t);
    return t / 10'000;
}

unsigned long long LimitMs(const doctest::TestCaseData& test) {
    if (g_override_ms) return g_override_ms;
    const char* suite = test.m_test_suite ? test.m_test_suite : "";
    const bool  slow  = !std::strcmp(suite, "gpu") || !std::strcmp(suite, "audio-hw") || !std::strcmp(suite, "large");
    return (slow ? 15ull : 5ull) * 60'000;
}

struct Listener : doctest::IReporter {
    explicit Listener(const doctest::ContextOptions&) {}
    void test_case_start(const doctest::TestCaseData& test) override {
        g_started_ms = AwakeMs();
        g_test       = &test;
    }
    void test_case_end(const doctest::CurrentTestCaseStats&) override { g_test = nullptr; }
    void report_query(const doctest::QueryData&) override {}
    void test_run_start() override {}
    void test_run_end(const doctest::TestRunStats&) override {}
    void test_case_reenter(const doctest::TestCaseData&) override {}
    void test_case_exception(const doctest::TestCaseException&) override {}
    void subcase_start(const doctest::SubcaseSignature&) override {}
    void subcase_end() override {}
    void log_assert(const doctest::AssertData&) override {}
    void log_message(const doctest::MessageData&) override {}
    void test_case_skipped(const doctest::TestCaseData&) override {}
};

constexpr DWORD kDumpTimeoutMs = 60'000;
std::wstring    g_dump_command;  // built up front: the stuck test may hold the heap lock

// A copy of this program writes the dump and then ends this process (RunDumpChild). Dumping from
// inside would suspend every other thread here, EndAnyway's included, and could then block for good
// on a lock one of them holds.
void RunDumper() {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, g_dump_command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) return;
    WaitForSingleObject(pi.hProcess, kDumpTimeoutMs);
}

void Watch() {
    for (;;) {
        Sleep(500);
        const doctest::TestCaseData* test = g_test;
        if (!test || IsDebuggerPresent()) continue;
        const unsigned long long ran = AwakeMs() - g_started_ms;
        if (ran < LimitMs(*test) || test != g_test) continue;
        g_fired = true;
        // stderr: a test may have stdout pointed at NUL (StdoutSilencer).
        std::fprintf(stderr, "\nSTUCK after %llu s: \"%s\" (%s:%u)\n", ran / 1000, test->m_name, test->m_file.c_str(),
                     test->m_line);
        std::fflush(stderr);
        RunDumper();
        TerminateProcess(GetCurrentProcess(), kWatchdogExit);
    }
}

// Printing or starting the dumper can block on a lock the stuck test holds. Started up front: by
// then a new thread might not start either.
void EndAnyway() {
    while (!g_fired) Sleep(500);
    Sleep(kDumpTimeoutMs);
    TerminateProcess(GetCurrentProcess(), kWatchdogExit);
}

}  // namespace

REGISTER_LISTENER("watchdog", 1, Listener);

int RunDumpChild(const wchar_t* pid_text, const wchar_t* path) {
    const DWORD  pid    = wcstoul(pid_text, nullptr, 10);
    const HANDLE target = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!target) return 1;
    // A dump that hangs leaves the target suspended, so only this process can still end it.
    std::thread([target] {
        Sleep(kDumpTimeoutMs);
        TerminateProcess(target, kWatchdogExit);
        TerminateProcess(GetCurrentProcess(), 1);
    }).detach();
    BOOL   ok   = FALSE;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory);
        ok = MiniDumpWriteDump(target, pid, file, type, nullptr, nullptr, nullptr);
        CloseHandle(file);
    }
    std::fprintf(stderr, ok ? "  dump: %ls\n" : "  no dump written to %ls\n", path);
    std::fflush(stderr);
    TerminateProcess(target, kWatchdogExit);
    return ok ? 0 : 1;
}

void StartWatchdog() {
    wchar_t value[16] = {};
    if (GetEnvironmentVariableW(L"OMBRA_TEST_LIMIT", value, 16)) {
        wchar_t* end  = nullptr;
        g_override_ms = wcstoull(value, &end, 10) * 1000;
        if (end == value || *end) {
            g_override_ms = 0;
            std::fprintf(stderr, "OMBRA_TEST_LIMIT isn't a number of seconds; using the default limits\n");
        } else if (!g_override_ms) {
            return;
        }
    }
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_dump_command = L"\"" + std::wstring(exe) + L"\" --dump-stuck " + std::to_wstring(GetCurrentProcessId()) + L" \"" +
                     TestOutputPath(L"stuck-test.dmp") + L"\"";
    std::thread(Watch).detach();
    std::thread(EndAnyway).detach();
}

}  // namespace ombra::test
