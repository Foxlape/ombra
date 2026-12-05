// HEVC through the muxer without a GPU: hvcC from real parameter sets, an hvc1 track ffmpeg decodes,
// and the recording writer. NVENC's own HEVC is the gpu suite's (gpu_encode_tests.cpp).

#include <doctest/doctest.h>

#include "support/hevc_fixture.h"
#include "support/media_probe.h"
#include "support/test_env.h"

#include "ombra/clip_file.h"
#include "ombra/mux.h"
#include "ombra/util.h"

#include <filesystem>
#include <string>
#include <vector>

namespace ombra::test {

namespace {

std::vector<MuxAu> HevcAus(const HevcFixture& fx, size_t from = 0) {
    std::vector<MuxAu> aus;
    for (size_t i = from; i < fx.aus.size(); ++i) aus.push_back({fx.aus[i].annexb, fx.aus[i].idr, i - from});
    return aus;
}

}  // namespace

TEST_CASE("hevc: hvcC carries the SPS's profile, tier, level and format, and all three parameter sets") {
    const HevcFixture& fx = StandardHevcFixture();
    const std::vector<uint8_t> c = BuildHvcC(fx.params);
    REQUIRE(c.size() > 23);
    CHECK(c[0] == 1);              // configurationVersion
    CHECK((c[1] & 0x1F) == 1);     // general_profile_idc: Main
    CHECK(c[12] > 0);              // general_level_idc
    CHECK((c[16] & 3) == 1);       // chromaFormat 4:2:0
    CHECK((c[17] & 7) == 0);       // 8-bit luma
    CHECK((c[18] & 7) == 0);       // 8-bit chroma
    CHECK((c[21] & 3) == 3);       // 4-byte NAL lengths
    REQUIRE(c[22] == 3);           // VPS, SPS, PPS
    size_t at = 23;
    for (uint8_t want : {32, 33, 34}) {
        REQUIRE(at + 5 <= c.size());
        CHECK((c[at] & 0x3F) == want);
        CHECK((c[at] & 0x80) != 0);  // array_completeness
        CHECK(((c[at + 1] << 8) | c[at + 2]) == 1);
        at += 5 + ((c[at + 3] << 8) | c[at + 4]);
    }
    CHECK(at == c.size());
}

TEST_CASE("hevc: parameter sets missing give no hvcC") {
    const HevcFixture& fx = StandardHevcFixture();
    CHECK(BuildHvcC({}).empty());
    // The first AU without its parameter sets: slices only.
    std::vector<uint8_t> slices_only = fx.aus[1].annexb;
    CHECK(BuildHvcC(slices_only).empty());
}

TEST_CASE("hevc: MuxWriteMp4 writes an hvc1 track that decodes cleanly with the right key frames") {
    const HevcFixture& fx = StandardHevcFixture();
    const std::wstring file = TestOutputPath(L"hevc\\fixture.mp4");
    REQUIRE(EnsureParentDir(file));
    REQUIRE(MuxWriteMp4(file, fx.params, fx.width, fx.height, fx.fps, HevcAus(fx), {}, VideoCodec::HEVC));

    const ProbeInfo probe = Probe(file);
    REQUIRE_MESSAGE(probe.ok, probe.error);
    const auto video = probe.Of("video");
    REQUIRE(video.size() == 1);
    CHECK(video[0].codec_name == "hevc");
    CHECK(video[0].width == 320);
    CHECK(video[0].height == 180);
    CHECK(video[0].color_primaries == "bt709");
    CHECK(video[0].color_range == "tv");
    const std::string errors = DecodeErrors(file);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
    const VideoFrames frames = ProbeVideoFrames(file);
    CHECK(frames.count == 240);
    CHECK(frames.first_is_key);

    // The clip reader sees HEVC, and a lossless trim keeps it decodable.
    ClipInfo info;
    std::string error;
    REQUIRE_MESSAGE(ReadClipInfo(file, info, &error), error);
    CHECK(info.codec == VideoCodec::HEVC);
    const std::wstring trimmed = TestOutputPath(L"hevc\\trimmed.mp4");
    const TrimResult r = TrimClip(file, trimmed, 1.5, 3.0);
    REQUIRE_MESSAGE(r.ok, r.error);
    CHECK(r.start_s == doctest::Approx(1.0));
    CHECK(Probe(trimmed).Of("video").at(0).codec_name == "hevc");
    CHECK(ProbeVideoFrames(trimmed).count == 120);
    const std::string trim_errors = DecodeErrors(trimmed);
    CHECK_MESSAGE(trim_errors.empty(), "ffmpeg decode errors: " << trim_errors);
}

TEST_CASE("hevc: the recording writer streams an hvc1 file in chunks") {
    const HevcFixture& fx = StandardHevcFixture();
    const std::wstring file = TestOutputPath(L"hevc\\stream.mp4");
    REQUIRE(EnsureParentDir(file));
    Mp4StreamWriter w;
    REQUIRE(w.Open(file, fx.params, fx.width, fx.height, fx.fps, VideoCodec::HEVC, {}, {}));
    for (size_t i = 0; i < fx.aus.size(); ++i) {
        REQUIRE(w.WriteVideo(fx.aus[i].annexb, fx.aus[i].idr, i));
        if (i % 30 == 29) REQUIRE(w.Flush());
    }
    REQUIRE(w.Finish());
    CHECK(Probe(file).Of("video").at(0).codec_name == "hevc");
    CHECK(ProbeVideoFrames(file).count == 240);
    const std::string errors = DecodeErrors(file);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
}

}  // namespace ombra::test
