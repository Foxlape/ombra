// `--minimal`: hold back what each test prints, and show it only when the test fails.
//
// doctest's own minimal mode still prints every MESSAGE, production code printf()s on the save and
// screenshot paths, and a clean run ends without a word, just like one that was cut off. Here stdout
// goes to test-output.log in the run's folder while tests run. A failed test's part of it is copied
// to the real stdout, and the run ends with a count. stderr is left alone (watchdog, die()).
// OMBRA_TEST_VERBOSE turns this off.
#include "support/test_env.h"

#include <doctest/doctest.h>

#include <windows.h>

#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>

#include <chrono>
#include <cstdio>
#include <iostream>

namespace ombra::test {

namespace {

constexpr wchar_t kLogName[] = L"test-output.log";

struct QuietOutput : doctest::IReporter {
    explicit QuietOutput(const doctest::ContextOptions& options) : options_(options) {}

    void test_run_start() override {
        started_ = std::chrono::steady_clock::now();
        if (!options_.minimal || GetEnvironmentVariableW(L"OMBRA_TEST_VERBOSE", nullptr, 0) > 0) return;
        Flush();
        // Binary: the copy to stdout then goes through stdout's own newline translation, once.
        if (_wsopen_s(&log_fd_, TestOutputPath(kLogName).c_str(),
                      _O_RDWR | _O_CREAT | _O_TRUNC | _O_APPEND | _O_BINARY, _SH_DENYNO, _S_IREAD | _S_IWRITE) != 0) {
            log_fd_ = -1;
            return;
        }
        stdout_fd_ = _dup(_fileno(stdout));
        if (stdout_fd_ < 0) {
            _close(log_fd_);
            log_fd_ = -1;
            return;
        }
        // Unbuffered: a test that hangs or calls die() ends the process without a flush.
        std::setvbuf(stdout, nullptr, _IONBF, 0);
    }

    void test_case_start(const doctest::TestCaseData& test) override {
        if (log_fd_ < 0) return;
        Flush();
        _dup2(log_fd_, _fileno(stdout));
        // Names the test in the log, so a run that died shows where.
        std::printf("\n[test] %s\n", test.m_name);
        Flush();
        test_begin_ = _lseeki64(log_fd_, 0, SEEK_END);
    }

    // Runs before the console reporter's own test_case_end, so what that adds about a failure
    // follows the copy on the real stdout.
    void test_case_end(const doctest::CurrentTestCaseStats& stats) override {
        if (log_fd_ < 0 || stats.testCaseSuccess) return;
        Restore();
        _lseeki64(log_fd_, test_begin_, SEEK_SET);
        char buffer[4096];
        for (int n; (n = _read(log_fd_, buffer, sizeof(buffer))) > 0;)
            if (_write(stdout_fd_, buffer, static_cast<unsigned>(n)) < 0) break;
    }

    void test_run_end(const doctest::TestRunStats& stats) override {
        if (log_fd_ < 0) return;
        Restore();
        // After a failure doctest prints the counts itself.
        if (stats.numTestCasesFailed == 0) {
            const auto seconds =
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_).count();
            std::printf("%u passed, 0 failed, %u skipped (%lld s)\n", stats.numTestCasesPassingFilters,
                        stats.numTestCases - stats.numTestCasesPassingFilters, static_cast<long long>(seconds));
        }
        std::printf("full test output: %ls\n", TestOutputPath(kLogName).c_str());
        Flush();
    }

    void report_query(const doctest::QueryData&) override {}
    void test_case_reenter(const doctest::TestCaseData&) override {}
    void test_case_exception(const doctest::TestCaseException&) override {}
    void subcase_start(const doctest::SubcaseSignature&) override {}
    void subcase_end() override {}
    void log_assert(const doctest::AssertData&) override {}
    void log_message(const doctest::MessageData&) override {}
    void test_case_skipped(const doctest::TestCaseData&) override {}

private:
    static void Flush() {
        std::cout.flush();
        std::fflush(stdout);
    }
    void Restore() {
        Flush();
        _dup2(stdout_fd_, _fileno(stdout));
    }

    const doctest::ContextOptions&        options_;
    std::chrono::steady_clock::time_point started_;
    int                                   log_fd_     = -1;
    int                                   stdout_fd_  = -1;
    long long                             test_begin_ = 0;
};

}  // namespace

REGISTER_LISTENER("quiet-output", 1, QuietOutput);

}  // namespace ombra::test
