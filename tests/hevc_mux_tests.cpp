// HEVC in MP4 (hevc.cpp + mux.cpp + clip_file.cpp), headless, no GPU: a real x265 stream through
// MuxWriteMp4, checked by ffprobe/ffmpeg, which share no code with the muxer.

#include <doctest/doctest.h>

#include "support/hevc_fixture.h"
#include "support/media_probe.h"
#include "support/process.h"
#include "support/test_env.h"

#include "ombra/clip_file.h"
#include "ombra/hevc.h"
#include "ombra/mux.h"
#include "ombra/util.h"

#include <windows.h>

#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace ombra::test {

namespace {

std::vector<MuxAu> FixtureAus(const HevcFixture& fx) {
    std::vector<MuxAu> aus;
    for (size_t i = 0; i < fx.aus.size(); ++i) {
        MuxAu au;
        au.annexb      = fx.aus[i].annexb;
        au.is_keyframe = fx.aus[i].idr;
        au.tick_index  = i;
        aus.push_back(std::move(au));
    }
    return aus;
}

std::vector<uint8_t> ReadAll(const std::wstring& file) {
    std::ifstream in(file, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The payload of the first box named `type` found by a byte search (enough for one hvcC per file).
std::vector<uint8_t> FindBoxPayload(const std::vector<uint8_t>& file, const char* type) {
    for (size_t i = 4; i + 4 <= file.size(); ++i) {
        if (std::memcmp(file.data() + i, type, 4) != 0) continue;
        const size_t size = (size_t{file[i - 4]} << 24) | (size_t{file[i - 3]} << 16) | (size_t{file[i - 2]} << 8) | file[i - 1];
        if (size < 8 || i - 4 + size > file.size()) continue;
        return std::vector<uint8_t>(file.begin() + i + 4, file.begin() + i - 4 + size);
    }
    return {};
}

std::string ProbeLine(const std::wstring& file, const std::wstring& entries) {
    const ProcessResult r = RunProcess(Quote(FfprobePath()) + L" -v error -select_streams v:0 -show_entries " +
                                       entries + L" -of csv=p=0 " + Quote(file));
    REQUIRE(r.exit_code == 0);
    std::string out = r.out;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

// Packet indices ffprobe flags as key frames, in file order.
std::vector<size_t> KeyPackets(const std::wstring& file) {
    std::istringstream lines(ProbeLine(file, L"packet=flags"));
    std::vector<size_t> keys;
    std::string line;
    for (size_t i = 0; std::getline(lines, line); ++i)
        if (!line.empty() && line[0] == 'K') keys.push_back(i);
    return keys;
}

// NAL types of every video sample, read at the offsets ffprobe reports and walked as 4-byte
// length-prefixed NALs. Empty, with a failed CHECK, when a sample's lengths don't add up.
std::vector<std::vector<int>> SampleNalTypes(const std::wstring& file) {
    const std::vector<uint8_t> bytes = ReadAll(file);
    std::istringstream lines(ProbeLine(file, L"packet=pos,size"));
    std::vector<std::vector<int>> out;
    std::string line;
    while (std::getline(lines, line)) {
        size_t pos = 0, size = 0;
        char comma = 0;
        std::istringstream fields(line);
        REQUIRE((fields >> size >> comma >> pos));  // ffprobe's order, whatever the request's
        REQUIRE(pos + size <= bytes.size());
        std::vector<int> types;
        for (size_t p = pos; p < pos + size;) {
            REQUIRE(p + 6 <= pos + size);
            const size_t len = (size_t{bytes[p]} << 24) | (size_t{bytes[p + 1]} << 16) | (size_t{bytes[p + 2]} << 8) | bytes[p + 3];
            REQUIRE(p + 4 + len <= pos + size);
            types.push_back((bytes[p + 4] >> 1) & 0x3F);
            p += 4 + len;
        }
        out.push_back(std::move(types));
    }
    return out;
}

}  // namespace

TEST_CASE("hevc: the SPS parse reads x265's profile, level, chroma and bit depth") {
    const HevcFixture& fx = StandardHevcFixture();
    // The SPS is the second NAL of the header: skip the VPS's start code and bytes.
    const std::vector<uint8_t>& h = fx.vps_sps_pps;
    size_t sps = 0;
    for (size_t i = 4; i + 4 <= h.size(); ++i)
        if (h[i] == 0 && h[i + 1] == 0 && h[i + 2] == 0 && h[i + 3] == 1) { sps = i + 4; break; }
    size_t end = sps;
    while (end + 4 <= h.size() && !(h[end] == 0 && h[end + 1] == 0 && h[end + 2] == 0 && h[end + 3] == 1)) ++end;
    REQUIRE(sps != 0);
    HevcSpsInfo info;
    REQUIRE(ParseHevcSps(h.data() + sps, end - sps, info));
    CHECK(info.profile_idc == 1);   // Main
    CHECK(info.tier == 0);
    CHECK(info.level_idc == 60);    // level 2 (ffprobe: level=60)
    CHECK(info.chroma_format_idc == 1);
    CHECK(info.bit_depth_luma_minus8 == 0);
    CHECK(info.bit_depth_chroma_minus8 == 0);
    CHECK(info.width == 320);
    CHECK(info.height % 8 == 0);    // coded in whole minimum coding blocks, cropped to 180
    CHECK(info.height >= 180);

    HevcSpsInfo none;
    CHECK_FALSE(ParseHevcSps(h.data() + 4, sps - 8, none));  // the VPS is not an SPS
    CHECK_FALSE(ParseHevcSps(h.data() + sps, 6, none));      // cut before the bit depths
}

TEST_CASE("hevc: hvcC matches ffmpeg's for the same stream, byte for byte") {
    const HevcFixture& fx = StandardHevcFixture();
    const std::vector<uint8_t> ours = BuildHvcC(fx.vps_sps_pps);
    REQUIRE_FALSE(ours.empty());

    const std::wstring ref = TestOutputPath(L"hevc\\ffmpeg_ref.mp4");
    REQUIRE(EnsureParentDir(ref));
    const ProcessResult r = RunProcess(Quote(FfmpegPath()) + L" -v error -y -i " +
                                       Quote(std::wstring(OMBRA_TEST_FIXTURE_DIR) + L"/testsrc2_320x180_60fps_4s.hevc") +
                                       L" -c copy -tag:v hvc1 " + Quote(ref));
    REQUIRE_MESSAGE(r.exit_code == 0, r.err);
    const std::vector<uint8_t> theirs = FindBoxPayload(ReadAll(ref), "hvcC");
    REQUIRE_FALSE(theirs.empty());
    CHECK(ours == theirs);
}

TEST_CASE("hevc: a header without all three parameter sets gives no hvcC and fails the save") {
    const HevcFixture& fx = StandardHevcFixture();
    const std::vector<uint8_t> vps_only(fx.vps_sps_pps.begin(), fx.vps_sps_pps.begin() + 20);
    CHECK(BuildHvcC(vps_only).empty());
    const std::wstring file = TestOutputPath(L"hevc\\bad_header.mp4");
    REQUIRE(EnsureParentDir(file));
    DeleteFileW(file.c_str());
    CHECK_FALSE(MuxWriteMp4(file, vps_only, fx.width, fx.height, fx.fps, FixtureAus(fx), {}, VideoCodec::HEVC));
    CHECK(GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES);
}

TEST_CASE("hevc: MuxWriteMp4 writes an hvc1 track that decodes cleanly, parameter sets only in hvcC") {
    const HevcFixture& fx = StandardHevcFixture();
    const std::wstring file = TestOutputPath(L"hevc\\fixture.mp4");
    REQUIRE(EnsureParentDir(file));
    REQUIRE(MuxWriteMp4(file, fx.vps_sps_pps, fx.width, fx.height, fx.fps, FixtureAus(fx), {}, VideoCodec::HEVC));

    const ProbeInfo probe = Probe(file);
    REQUIRE_MESSAGE(probe.ok, probe.error);
    const auto video = probe.Of("video");
    REQUIRE(video.size() == 1);
    CHECK(video[0].codec_name == "hevc");
    CHECK(video[0].width == 320);
    CHECK(video[0].height == 180);
    CHECK(video[0].color_primaries == "bt709");
    CHECK(video[0].color_range == "tv");
    CHECK(ProbeLine(file, L"stream=codec_tag_string") == "hvc1");

    const std::string errors = DecodeErrors(file);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
    const VideoFrames frames = ProbeVideoFrames(file);
    CHECK(frames.count == 240);
    CHECK(frames.first_is_key);
    CHECK(KeyPackets(file) == std::vector<size_t>{0, 60, 120, 180});

    const auto samples = SampleNalTypes(file);
    REQUIRE(samples.size() == 240);
    for (size_t i = 0; i < samples.size(); ++i) {
        CHECK(!samples[i].empty());
        for (int t : samples[i]) CHECK_MESSAGE((t < 32 || t > 34), "sample " << i << " carries NAL type " << t);
    }
}

TEST_CASE("hevc: ReadClipInfo and a keyframe trim keep HEVC") {
    const HevcFixture& fx = StandardHevcFixture();
    const std::wstring file = TestOutputPath(L"hevc\\trim_src.mp4");
    REQUIRE(EnsureParentDir(file));
    REQUIRE(MuxWriteMp4(file, fx.vps_sps_pps, fx.width, fx.height, fx.fps, FixtureAus(fx), {}, VideoCodec::HEVC));
    ClipInfo info;
    REQUIRE(ReadClipInfo(file, info));
    CHECK(info.codec == VideoCodec::HEVC);
    CHECK(info.width == 320);
    CHECK(info.height == 180);
    CHECK(info.keyframes_s.size() == 4);

    const std::wstring trimmed = TestOutputPath(L"hevc\\trimmed.mp4");
    const TrimResult t = TrimClip(file, trimmed, 1.0, 3.0);
    REQUIRE_MESSAGE(t.ok, t.error);
    CHECK(DecodeErrors(trimmed).empty());
    CHECK(ProbeVideoFrames(trimmed).count == 120);
    CHECK(ProbeLine(trimmed, L"stream=codec_tag_string") == "hvc1");
    ClipInfo after;
    REQUIRE(ReadClipInfo(trimmed, after));
    CHECK(after.codec == VideoCodec::HEVC);
    // The trim rebuilt hvcC from the one it read: the same bytes.
    CHECK(FindBoxPayload(ReadAll(trimmed), "hvcC") == FindBoxPayload(ReadAll(file), "hvcC"));
}

TEST_CASE("hevc: an ffmpeg hev1 copy with in-band parameter sets reads and trims") {
    const std::wstring file = TestOutputPath(L"hevc\\hev1.mp4");
    REQUIRE(EnsureParentDir(file));
    const ProcessResult r = RunProcess(Quote(FfmpegPath()) + L" -v error -y -r 60 -i " +
                                       Quote(std::wstring(OMBRA_TEST_FIXTURE_DIR) + L"/testsrc2_320x180_60fps_4s.hevc") +
                                       L" -c copy -tag:v hev1 " + Quote(file));
    REQUIRE_MESSAGE(r.exit_code == 0, r.err);
    ClipInfo info;
    std::string error;
    REQUIRE_MESSAGE(ReadClipInfo(file, info, &error), error);
    CHECK(info.codec == VideoCodec::HEVC);
    const std::wstring trimmed = TestOutputPath(L"hevc\\hev1_trimmed.mp4");
    const TrimResult t = TrimClip(file, trimmed, 1.0, 3.0);
    REQUIRE_MESSAGE(t.ok, t.error);
    CHECK(DecodeErrors(trimmed).empty());
    CHECK(ProbeVideoFrames(trimmed).count == 120);
}

TEST_CASE("hevc: Recover makes an abandoned HEVC recording plain, zeroed tail cut") {
    const HevcFixture& fx = StandardHevcFixture();
    // Fragments end before each key frame (every 60): 180 frames out, the 10 after never written.
    const std::wstring file = TestOutputPath(L"hevc\\recover.mp4");
    REQUIRE(EnsureParentDir(file));
    {
        Mp4FragmentedWriter w;
        REQUIRE(w.Open(file, fx.vps_sps_pps, fx.width, fx.height, fx.fps, VideoCodec::HEVC, {}, {}));
        for (size_t i = 0; i < 190; ++i) REQUIRE(w.AddVideo({fx.aus[i].idr, i}, fx.aus[i].annexb));
    }
    // Zeros over the last fragment's samples, as a power cut can leave under whole boxes.
    std::vector<uint8_t> bytes = ReadAll(file);
    uint64_t last_mdat = 0;
    for (uint64_t pos = 0; pos + 8 <= bytes.size();) {
        const uint64_t box = (uint64_t{bytes[pos]} << 24) | (uint64_t{bytes[pos + 1]} << 16) |
                             (uint64_t{bytes[pos + 2]} << 8) | bytes[pos + 3];
        REQUIRE(box >= 8);
        if (std::memcmp(bytes.data() + pos + 4, "mdat", 4) == 0) last_mdat = pos;
        pos += box;
    }
    REQUIRE(last_mdat != 0);
    std::fill(bytes.begin() + static_cast<ptrdiff_t>(last_mdat + 8), bytes.end(), uint8_t{0});
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    const Mp4FragmentedWriter::Recovered r = Mp4FragmentedWriter::Recover(file, {});
    REQUIRE_MESSAGE(r.result == Mp4FragmentedWriter::Recovery::kRecovered, r.detail);
    CHECK(r.video_ms == 2000);
    const std::string errors = DecodeErrors(file);
    CHECK_MESSAGE(errors.empty(), "ffmpeg decode errors: " << errors);
    CHECK(ProbeVideoFrames(file).count == 120);
    CHECK(KeyPackets(file) == std::vector<size_t>{0, 60});
    ClipInfo clip;
    REQUIRE(ReadClipInfo(file, clip));
    CHECK(clip.codec == VideoCodec::HEVC);
}

}  // namespace ombra::test
