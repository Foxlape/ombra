// A real, decodable HEVC elementary stream (tests/fixtures/*.hevc, made with x265) split into access
// units, so HEVC saves can be fed through Ring and the muxer without a GPU. Made with:
//   ffmpeg -f lavfi -i testsrc2=size=320x180:rate=60:duration=4 -pix_fmt yuv420p -c:v libx265
//     -preset fast -x265-params "keyint=60:min-keyint=60:scenecut=0:open-gop=0:bframes=0:aud=1:repeat-headers=1:
//     colorprim=bt709:transfer=bt709:colormatrix=bt709:range=limited" -f hevc <out>
//
// The VPS/SPS/PPS are x265's, not NVENC's: what they show about hvcC is the parse of real parameter
// sets, not what NVENC writes (the gpu suite checks that).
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
    std::vector<uint8_t> params;  // the first VPS, SPS and PPS, 4-byte start codes
    uint32_t             width  = 320;
    uint32_t             height = 180;
    uint32_t             fps    = 60;
    std::vector<Au>      aus;
};

// testsrc2 320x180, 60 fps, 4 s, IDR every 60 frames, no B-frames.
const HevcFixture& StandardHevcFixture();

}  // namespace ombra::test
