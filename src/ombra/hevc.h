// HEVC bitstream helpers for the MP4 muxer: NAL unit types and the SPS fields the hvcC record
// (ISO/IEC 14496-15 §8.3.3) carries. Written from ITU-T H.265 §7.3; see hevc.cpp.
#pragma once

#include <cstddef>
#include <cstdint>

namespace ombra {

// H.265 Table 7-1, the types the muxer and the clip reader act on.
inline constexpr uint8_t kHevcNalVps = 32;
inline constexpr uint8_t kHevcNalSps = 33;
inline constexpr uint8_t kHevcNalPps = 34;
inline constexpr uint8_t kHevcNalAud = 35;

// nal_unit_type from the first byte of the two-byte NAL header.
inline uint8_t HevcNalType(uint8_t first_byte) { return (first_byte >> 1) & 0x3F; }

// The parts of a sequence parameter set hvcC repeats: the general profile_tier_level, chroma format,
// bit depths and sub-layer count.
struct HevcSpsInfo {
    uint8_t  profile_space = 0;
    uint8_t  tier = 0;
    uint8_t  profile_idc = 0;
    uint32_t profile_compatibility = 0;
    uint64_t constraint_flags = 0;  // the 48 bits after the compatibility flags
    uint8_t  level_idc = 0;
    uint8_t  max_sub_layers = 1;    // sps_max_sub_layers_minus1 + 1
    bool     temporal_id_nested = false;
    uint8_t  chroma_format_idc = 1;
    uint8_t  bit_depth_luma_minus8 = 0;
    uint8_t  bit_depth_chroma_minus8 = 0;
    uint32_t width = 0, height = 0;  // pic_width/height_in_luma_samples, before the conformance window
};

// Parses an SPS NAL (two-byte header included, no start code, emulation prevention bytes still in).
// False when it isn't an SPS or ends before the bit depths.
bool ParseHevcSps(const uint8_t* nal, size_t size, HevcSpsInfo& out);

}  // namespace ombra
