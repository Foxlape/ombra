// Which video codec a segment was encoded with. Shared by the encoders (what they opened), the ring
// (per segment) and the muxer (which sample entry to write).
#pragma once

#include <string_view>

namespace ombra {

enum class VideoCodec { H264, AV1, HEVC };

// encode.codec's config values. No encoder makes HEVC yet: the muxer and clip reader do (saved
// clips, ffmpeg copies), so "hevc" isn't a value to parse.
inline const char* VideoCodecName(VideoCodec c) {
    return c == VideoCodec::AV1 ? "av1" : c == VideoCodec::HEVC ? "hevc" : "h264";
}
inline VideoCodec ParseVideoCodec(std::string_view s) { return s == "h264" ? VideoCodec::H264 : VideoCodec::AV1; }

}  // namespace ombra
