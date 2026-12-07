// FormatConverter (audio_format.h): every mix format a driver can hand us reads correctly or fails
// that one source. No audio device involved.
#include "ombra/audio_format.h"

#include <doctest/doctest.h>

#include <vector>

using ombra::FormatConverter;

namespace {

WAVEFORMATEX Plain(WORD tag, WORD channels, WORD bits, DWORD rate = 48000) {
    WAVEFORMATEX f{};
    f.wFormatTag = tag;
    f.nChannels = channels;
    f.nSamplesPerSec = rate;
    f.wBitsPerSample = bits;
    f.nBlockAlign = static_cast<WORD>(channels * bits / 8);
    f.nAvgBytesPerSec = rate * f.nBlockAlign;
    return f;
}

WAVEFORMATEXTENSIBLE Extensible(DWORD subformat, WORD channels, WORD bits) {
    WAVEFORMATEXTENSIBLE e{};
    e.Format = Plain(WAVE_FORMAT_EXTENSIBLE, channels, bits);
    e.Format.cbSize = 22;
    e.SubFormat.Data1 = subformat;
    return e;
}

template <typename T>
std::vector<int16_t> Convert(const WAVEFORMATEX& f, const std::vector<T>& samples, uint32_t frames) {
    FormatConverter c;
    REQUIRE(c.Configure(&f, true));
    std::vector<int16_t> out;
    c.Convert(reinterpret_cast<const uint8_t*>(samples.data()), frames, out);
    return out;
}

}  // namespace

TEST_CASE("audio format: plain IEEE float reads, it used to kill the engine") {
    const auto out = Convert(Plain(WAVE_FORMAT_IEEE_FLOAT, 2, 32), std::vector<float>{0.5f, -0.5f}, 1);
    REQUIRE(out.size() == 2);
    CHECK(out[0] == 16384);
    CHECK(out[1] == -16384);
}

TEST_CASE("audio format: extensible float and 32-bit integer read") {
    const auto f = Extensible(3, 2, 32);
    const auto a = Convert(f.Format, std::vector<float>{0.25f, -1.0f}, 1);
    CHECK(a[0] == 8192);
    CHECK(a[1] == -32767);

    const auto i = Extensible(1, 2, 32);
    const auto b = Convert(i.Format, std::vector<int32_t>{1 << 30, -(1 << 30)}, 1);
    CHECK(b[0] == 16384);
    CHECK(b[1] == -16384);
}

TEST_CASE("audio format: packed 24-bit keeps the sign and the frame stride") {
    // Two stereo frames: 0.5, -0.5, then 0.25, -0.25.
    const std::vector<uint8_t> bytes = {0x00, 0x00, 0x40, 0x00, 0x00, 0xC0,
                                        0x00, 0x00, 0x20, 0x00, 0x00, 0xE0};
    const auto out = Convert(Plain(WAVE_FORMAT_PCM, 2, 24), bytes, 2);
    REQUIRE(out.size() == 4);
    CHECK(out[0] == 16384);
    CHECK(out[1] == -16384);
    CHECK(out[2] == 8192);
    CHECK(out[3] == -8192);
}

TEST_CASE("audio format: 64-bit float reads") {
    const auto f = Extensible(3, 2, 64);
    const auto out = Convert(f.Format, std::vector<double>{0.5, -0.5}, 1);
    CHECK(out[0] == 16384);
    CHECK(out[1] == -16384);
}

TEST_CASE("audio format: mono duplicates") {
    const auto mono = Convert(Plain(WAVE_FORMAT_PCM, 1, 16), std::vector<int16_t>{16384}, 1);
    CHECK(mono[0] == mono[1]);
}

TEST_CASE("audio format: 7.1 keeps stereo at full level, left on the left, no LFE") {
    // A 7.1 headset (FL FR FC LFE BL BR SL SR). Stereo apps play only into FL/FR, so those must
    // come through untouched: averaging all eight cost 18 dB and turned stereo into mono.
    auto f = Extensible(3, 8, 32);
    f.dwChannelMask = 0x63F;
    const auto out = Convert(f.Format,
                             std::vector<float>{0.5f, 0, 0, 0, 0, 0, 0, 0,     // FL
                                                0, 0.5f, 0, 0, 0, 0, 0, 0,     // FR
                                                0, 0, 0.5f, 0, 0, 0, 0, 0,     // FC
                                                0, 0, 0, 0.9f, 0, 0, 0, 0,     // LFE
                                                0, 0, 0, 0, 0, 0, 0.4f, 0,     // SL
                                                0, 0, 0, 0, 0, 0.4f, 0, 0,     // BR
                                                1.0f, 0, 1.0f, 0, 0, 0, 0, 0}, // FL + FC: clips
                             7);
    REQUIRE(out.size() == 14);
    CHECK(out[0] == 16384);
    CHECK(out[1] == 0);
    CHECK(out[2] == 0);
    CHECK(out[3] == 16384);
    CHECK(out[4] == 11585);  // centre at -3 dB on both sides
    CHECK(out[5] == 11585);
    CHECK(out[6] == 0);      // LFE dropped
    CHECK(out[7] == 0);
    CHECK(out[8] == 9268);   // side left at -3 dB, left only
    CHECK(out[9] == 0);
    CHECK(out[10] == 0);
    CHECK(out[11] == 9268);  // back right, right only
    CHECK(out[12] == 32767);
    CHECK(out[13] == 23170);
}

TEST_CASE("audio format: 5.1 without a channel mask uses the standard layout") {
    const auto out = Convert(Plain(WAVE_FORMAT_IEEE_FLOAT, 6, 32),
                             std::vector<float>{0.6f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.6f}, 2);
    REQUIRE(out.size() == 4);
    CHECK(out[0] == 19660);
    CHECK(out[1] == 0);
    CHECK(out[2] == 0);       // BR goes right
    CHECK(out[3] == 13902);
}

TEST_CASE("audio format: an odd channel count with no layout still averages") {
    const auto out = Convert(Plain(WAVE_FORMAT_IEEE_FLOAT, 3, 32), std::vector<float>{0.3f, 0.3f, 0.3f}, 1);
    CHECK(out[0] == 9830);
    CHECK(out[1] == 9830);
}

TEST_CASE("audio format: four channels fold by speaker on loopback, but a mic array averages") {
    // Every capsule of a mic array hears the same voice: summing by speaker would raise it ~4.6 dB.
    const auto quad = Plain(WAVE_FORMAT_IEEE_FLOAT, 4, 32);
    const std::vector<float> voice{0.5f, 0.5f, 0.5f, 0.5f};
    auto run = [&](bool loopback) {
        FormatConverter c;
        REQUIRE(c.Configure(&quad, loopback));
        std::vector<int16_t> out;
        c.Convert(reinterpret_cast<const uint8_t*>(voice.data()), 1, out);
        return out;
    };
    const auto mic = run(false);
    CHECK(mic[0] == 16384);
    CHECK(mic[1] == 16384);
    const auto loopback = run(true);
    CHECK(loopback[0] == 27968);  // FL + BL at -3 dB
    CHECK(loopback[1] == 27968);
}

TEST_CASE("audio format: an unknown format fails the source, without dying") {
    FormatConverter c;
    auto eight_bit = Plain(WAVE_FORMAT_PCM, 2, 8);
    CHECK_FALSE(c.Configure(&eight_bit, true));
    auto float16 = Plain(WAVE_FORMAT_IEEE_FLOAT, 2, 16);
    CHECK_FALSE(c.Configure(&float16, true));
    auto adpcm = Plain(WAVE_FORMAT_ADPCM, 2, 16);
    CHECK_FALSE(c.Configure(&adpcm, true));
    auto no_channels = Plain(WAVE_FORMAT_PCM, 0, 16);
    CHECK_FALSE(c.Configure(&no_channels, true));
    auto unknown_sub = Extensible(0x7777, 2, 16);
    CHECK_FALSE(c.Configure(&unknown_sub.Format, true));
}
