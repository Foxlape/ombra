// A real, decodable HEVC elementary stream (tests/fixtures/*.hevc, made with x265) split into access
// units, so HEVC saves can be fed through the muxer without a GPU. Made with:
//   ffmpeg -f lavfi -i testsrc2=size=320x180:rate=60:duration=4 -pix_fmt yuv420p -c:v libx265
//     -preset fast -x265-params "keyint=60:min-keyint=60:scenecut=0:bframes=0:repeat-headers=1:
//     aud=1:open-gop=0:info=0:colorprim=bt709:transfer=bt709:colormatrix=bt709:range=limited"
//     -f hevc <out>
//
// The parameter sets are x265's, not NVENC's or AMF's: what this shows about hvcC is the parse of a
// real SPS, not what a given hardware encoder writes.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ombra::test {

struct HevcFixture {
    struct Au {
        std::vector<uint8_t> annexb;  // AUD removed; in-band VPS/SPS/PPS kept on IDRs, as NVENC emits
        bool                 idr = false;
    };
    std::vector<uint8_t> vps_sps_pps;  // the first of each, 4-byte start codes
    uint32_t             width  = 0;
    uint32_t             height = 0;
    uint32_t             fps    = 0;
    std::vector<Au>      aus;
};

// Splits on AUD NALs. Written from H.265 §7.3.1.2 independently of src/ombra/hevc.cpp.
bool LoadHevcFixture(const std::wstring& path, uint32_t width, uint32_t height, uint32_t fps,
                     HevcFixture& out, std::string& error);

// testsrc2 320x180 (coded 320x184, cropped by the SPS), 60 fps, 4 s, an IDR every 60 frames, no B-frames.
const HevcFixture& StandardHevcFixture();

}  // namespace ombra::test
