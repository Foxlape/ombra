// ExitWatchdog (exit_watchdog.h): a named step that runs past its limit is reported once, by name.

#include <doctest/doctest.h>

#include "ombra/exit_watchdog.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace ombra::test {

namespace {
struct Seen {
    std::atomic<int>         calls{0};
    std::atomic<const char*> step{nullptr};
};
}  // namespace

TEST_CASE("ExitWatchdog: a stuck step is reported by name, once") {
    Seen s;
    {
        ExitWatchdog w(60, [&](const char* step) { s.step = step; ++s.calls; });
        w.Step("controller stop");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    CHECK(s.calls == 1);
    CHECK(std::string(s.step.load()) == "controller stop");
}

TEST_CASE("ExitWatchdog: steps that keep moving, or have no limit, are never reported") {
    Seen s;
    {
        ExitWatchdog w(1000, [&](const char* step) { s.step = step; ++s.calls; });
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));  // not started: no step yet
        for (const char* step : {"a", "b", "c", "c"}) {  // the same step again restarts its clock
            w.Step(step);
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
        }
        w.Step(nullptr);  // a save writing its file
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    }
    CHECK(s.calls == 0);
}

}  // namespace ombra::test
