#include "support/hevc_fixture.h"

#include <doctest/doctest.h>

#include <fstream>
#include <iterator>

namespace ombra::test {

namespace {

bool LoadHevcFixture(const std::wstring& path, HevcFixture& out, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open fixture";
        return false;
    }
    const std::vector<uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // NAL payload spans between start codes.
    std::vector<std::pair<size_t, size_t>> nals;
    size_t p = 0, begin = SIZE_MAX;
    while (p + 3 <= d.size()) {
        if (d[p] == 0 && d[p + 1] == 0 && (d[p + 2] == 1 || (p + 4 <= d.size() && d[p + 2] == 0 && d[p + 3] == 1))) {
            const size_t len = d[p + 2] == 1 ? 3 : 4;
            if (begin != SIZE_MAX) nals.push_back({begin, p});
            begin = p + len;
            p += len;
            continue;
        }
        ++p;
    }
    if (begin != SIZE_MAX) nals.push_back({begin, d.size()});

    static constexpr uint8_t kStart[4] = {0, 0, 0, 1};
    bool have[3] = {false, false, false};
    out.aus.clear();
    for (const auto& [b, e] : nals) {
        if (e <= b + 1) continue;
        const uint8_t type = (d[b] >> 1) & 0x3F;
        if (type == 35) {  // AUD: a new access unit
            out.aus.push_back({});
            continue;
        }
        if (out.aus.empty()) out.aus.push_back({});
        if (type >= 32 && type <= 34 && !have[type - 32]) {
            have[type - 32] = true;
            out.params.insert(out.params.end(), kStart, kStart + 4);
            out.params.insert(out.params.end(), d.begin() + b, d.begin() + e);
        }
        if (type == 19 || type == 20) out.aus.back().idr = true;
        auto& au = out.aus.back().annexb;
        au.insert(au.end(), kStart, kStart + 4);
        au.insert(au.end(), d.begin() + b, d.begin() + e);
    }
    if (!have[0] || !have[1] || !have[2]) {
        error = "no VPS/SPS/PPS";
        return false;
    }
    if (out.aus.size() != 240 || !out.aus.front().idr) {
        error = "expected 240 access units starting on an IDR, got " + std::to_string(out.aus.size());
        return false;
    }
    return true;
}

}  // namespace

const HevcFixture& StandardHevcFixture() {
    static const HevcFixture fixture = [] {
        HevcFixture f;
        std::string error;
        if (!LoadHevcFixture(std::wstring(OMBRA_TEST_FIXTURE_DIR) + L"/testsrc2_320x180_60fps_4s.hevc", f, error))
            FAIL("standard HEVC fixture: " << error);
        return f;
    }();
    return fixture;
}

}  // namespace ombra::test
