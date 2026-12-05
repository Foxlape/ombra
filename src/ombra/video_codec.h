// Which video codec a segment was encoded with. Shared by the encoders (what they opened), the ring
// (per segment) and the muxer (which sample entry to write).
#pragma once

#include <string_view>

namespace ombra {

// HEVC is H.265 (Main profile, 8-bit 4:2:0): what an NVIDIA GPU before RTX 40 has instead of AV1.
enum class VideoCodec { H264, AV1, HEVC };

// encode.codec's config values.
inline const char* VideoCodecName(VideoCodec c) {
    return c == VideoCodec::AV1 ? "av1" : c == VideoCodec::HEVC ? "hevc" : "h264";
}
inline VideoCodec ParseVideoCodec(std::string_view s) {
    return s == "h264" ? VideoCodec::H264 : s == "hevc" ? VideoCodec::HEVC : VideoCodec::AV1;
}

}  // namespace ombra
