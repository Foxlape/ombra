// QsvEncoder's pure pieces. Headless: nothing here loads Intel's runtime or touches a GPU. The encoder
// itself is exercised by the "gpu" suite (gpu_encode_tests.cpp) on a machine with an Intel GPU.

#include <doctest/doctest.h>

#include "ombra/qsv_encoder.h"

namespace ombra::test {

namespace {

const mfxExtBuffer* Find(const QsvParams& p, mfxU32 id) {
    for (int i = 0; i < p.video.NumExtParam; ++i)
        if (p.video.ExtParam[i]->BufferId == id) return p.video.ExtParam[i];
    return nullptr;
}

QsvRequest Request(VideoCodec codec, uint32_t w = 1920, uint32_t h = 1080) {
    QsvRequest r;
    r.codec        = codec;
    r.width        = w;
    r.height       = h;
    r.fps          = 60;
    r.bitrate_kbps = 20000;
    r.keyframe_sec = 2;
    return r;
}

}  // namespace

TEST_CASE("QsvBitrateFor: rates past 16 bits keep their value through the multiplier") {
    for (const uint32_t kbps : {1000u, 20000u, 65535u, 65536u, 120000u, 500000u, 1000000u}) {
        CAPTURE(kbps);
        const uint32_t   peak = kbps + kbps / 4;
        const QsvBitrate b    = QsvBitrateFor(kbps, peak);
        // Within one step of the multiplier, never above what was asked.
        CHECK(uint32_t{b.target} * b.multiplier <= kbps);
        CHECK(uint32_t{b.target} * b.multiplier + b.multiplier > kbps);
        CHECK(uint32_t{b.peak} * b.multiplier <= peak);
        CHECK(uint32_t{b.peak} * b.multiplier + b.multiplier > peak);
        // One second at the peak, in kilobytes.
        CHECK(uint32_t{b.buffer_kb} * b.multiplier >= peak / 8);
    }
    CHECK(QsvBitrateFor(20000, 25000).multiplier == 1);
    CHECK(QsvBitrateFor(20000, 10000).peak == 20000);  // a peak under the target is the target
}

TEST_CASE("QsvTargetUsageFor: presets map end to end, and one that can't keep up becomes the fastest") {
    // A GPU quick enough for anything here.
    CHECK(QsvTargetUsageFor("p1", 1000, 1920, 1080, 60) == 7);
    CHECK(QsvTargetUsageFor("p4", 1000, 1920, 1080, 60) == 4);
    CHECK(QsvTargetUsageFor("p7", 1000, 1920, 1080, 60) == 1);
    CHECK(QsvTargetUsageFor("bogus", 1000, 1920, 1080, 60) == 4);
    CHECK(QsvTargetUsageFor("", 1000, 1920, 1080, 60) == 4);
    // 1080p H.264 at 7.7 ms on a 10th gen iGPU: fits half of a 60 fps frame, not of a 120 fps one,
    // nor at 1440p.
    CHECK(QsvTargetUsageFor("p4", 7700, 1920, 1080, 60) == 4);
    CHECK(QsvTargetUsageFor("p4", 7700, 1920, 1080, 120) == 7);
    CHECK(QsvTargetUsageFor("p4", 7700, 2560, 1440, 60) == 7);
    // The better presets cost more than the balanced one.
    CHECK(QsvTargetUsageFor("p7", 7700, 1920, 1080, 60) == 7);
    // Unknown speed: a slow GPU is assumed.
    CHECK(QsvTargetUsageFor("p4", 0, 1920, 1080, 60) == 7);
    CHECK(QsvTargetUsageFor("p4", 0, 1280, 720, 60) == 4);
}

TEST_CASE("QsvParams: every codec is one frame in, one frame out, with an IDR on each GOP") {
    for (const VideoCodec codec : {VideoCodec::H264, VideoCodec::HEVC, VideoCodec::AV1}) {
        CAPTURE(VideoCodecName(codec));
        const QsvParams p(Request(codec));
        CHECK(p.video.AsyncDepth == 1);
        CHECK(p.video.IOPattern == MFX_IOPATTERN_IN_VIDEO_MEMORY);
        CHECK(p.video.mfx.GopRefDist == 1);
        CHECK(p.video.mfx.GopPicSize == 120);
        CHECK(p.video.mfx.IdrInterval == (codec == VideoCodec::HEVC ? 1 : 0));
        // 1080 lines sit in a 1088-line frame, cropped back.
        CHECK(p.video.mfx.FrameInfo.Width == 1920);
        CHECK(p.video.mfx.FrameInfo.Height == 1088);
        CHECK(p.video.mfx.FrameInfo.CropW == 1920);
        CHECK(p.video.mfx.FrameInfo.CropH == 1080);
        const auto* signal = reinterpret_cast<const mfxExtVideoSignalInfo*>(Find(p, MFX_EXTBUFF_VIDEO_SIGNAL_INFO));
        REQUIRE(signal);
        CHECK(signal->VideoFullRange == 0);
        CHECK(signal->MatrixCoefficients == 1);
    }
    CHECK(QsvParams(Request(VideoCodec::H264)).video.mfx.CodecId == MFX_CODEC_AVC);
    CHECK(QsvParams(Request(VideoCodec::HEVC)).video.mfx.CodecId == MFX_CODEC_HEVC);
    CHECK(QsvParams(Request(VideoCodec::AV1)).video.mfx.CodecId == MFX_CODEC_AV1);
    QsvRequest long_gop   = Request(VideoCodec::H264);
    long_gop.fps          = 480;
    long_gop.keyframe_sec = 600;
    CHECK(QsvParams(long_gop).video.mfx.GopPicSize == 65535);  // not wrapped
}

TEST_CASE("QsvParams: rate control") {
    QsvRequest r = Request(VideoCodec::H264);
    {
        const QsvParams p(r);
        CHECK(p.video.mfx.RateControlMethod == MFX_RATECONTROL_VBR);
        CHECK(p.video.mfx.TargetKbps == 20000);
        CHECK(p.video.mfx.MaxKbps == 25000);
        CHECK(p.video.mfx.BufferSizeInKB == 3125);
    }
    r.options.max_bitrate_kbps = 30000;
    CHECK(QsvParams(r).video.mfx.MaxKbps == 30000);
    r.options.rate_control = "cbr";
    {
        const QsvParams p(r);
        CHECK(p.video.mfx.RateControlMethod == MFX_RATECONTROL_CBR);
        CHECK(p.video.mfx.MaxKbps == 20000);
    }
    r.options.rate_control = "cqp";
    r.options.cq           = 20;
    {
        const QsvParams p(r);
        CHECK(p.video.mfx.RateControlMethod == MFX_RATECONTROL_CQP);
        CHECK(p.video.mfx.QPI == 20);
        CHECK(p.video.mfx.QPP == 20);
    }
    r.codec = VideoCodec::AV1;
    CHECK(QsvParams(r).video.mfx.QPI == 80);  // its scale runs to 255
    r.options.cq = 63;
    CHECK(QsvParams(r).video.mfx.QPI == 252);
    r.options.cq = 0;
    CHECK(QsvParams(r).video.mfx.QPI == 1);  // 0 is "not set"
}

TEST_CASE("QsvParams: AV1 turns IVF headers off where the runtime knows the setting, and tiles 4K") {
    QsvRequest r = Request(VideoCodec::AV1);
    r.api_major  = 2;
    r.api_minor  = 4;
    CHECK_FALSE(Find(QsvParams(r), MFX_EXTBUFF_AV1_BITSTREAM_PARAM));
    r.api_minor = 5;
    {
        const QsvParams p(r);
        const auto*     stream = reinterpret_cast<const mfxExtAV1BitstreamParam*>(Find(p, MFX_EXTBUFF_AV1_BITSTREAM_PARAM));
        REQUIRE(stream);
        CHECK(stream->WriteIVFHeaders == MFX_CODINGOPTION_OFF);
        CHECK_FALSE(Find(p, MFX_EXTBUFF_AV1_TILE_PARAM));
        CHECK(p.video.mfx.LowPower == MFX_CODINGOPTION_ON);
    }
    r.width  = 3840;
    r.height = 2160;
    CHECK(Find(QsvParams(r), MFX_EXTBUFF_AV1_TILE_PARAM));
    r.codec = VideoCodec::HEVC;
    CHECK_FALSE(Find(QsvParams(r), MFX_EXTBUFF_AV1_TILE_PARAM));
}

}  // namespace ombra::test
