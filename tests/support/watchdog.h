// Ends a test run that is stuck: names the test, writes a minidump, exits with kWatchdogExit.
#pragma once

namespace ombra::test {

constexpr unsigned kWatchdogExit = 124;

// Call once before doctest runs. A test may take 5 minutes, or 15 in the gpu, audio-hw and large
// suites; OMBRA_TEST_LIMIT (seconds) overrides both, and 0 turns the watchdog off. Time the PC
// spends asleep doesn't count, and nothing happens under a debugger.
void StartWatchdog();

// `ombra-tests --dump-stuck PID PATH`, started by the watchdog: dumps that process, then ends it.
int RunDumpChild(const wchar_t* pid, const wchar_t* path);

}  // namespace ombra::test
