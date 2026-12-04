// Written from ITU-T H.265 (§7.3.1.2 nal_unit_header, §7.3.2.2 seq_parameter_set_rbsp, §7.3.3
// profile_tier_level, §7.4.2 emulation prevention). Only the SPS fields up to the bit depths are
// read: hvcC's min_spatial_segmentation_idc (in the VUI) is written as 0, as FFmpeg's hvcC writer
// does when it finds none.
#include "ombra/hevc.h"

#include <vector>

namespace ombra {

namespace {

// MSB-first reader over an RBSP. Reading past the end returns zeros and sets `overrun`, checked
// once by the caller.
class RbspReader {
public:
    explicit RbspReader(std::vector<uint8_t> rbsp) : d_(std::move(rbsp)) {}

    uint32_t Bits(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            uint32_t bit = 0;
            if (pos_ < d_.size() * 8) bit = (d_[pos_ / 8] >> (7 - pos_ % 8)) & 1;
            else overrun = true;
            ++pos_;
            v = (v << 1) | bit;
        }
        return v;
    }
    void Skip(size_t n) {
        pos_ += n;
        if (pos_ > d_.size() * 8) overrun = true;
    }
    // ue(v), §9.2. More than 31 leading zeros is not a value any field here can take.
    uint32_t Ue() {
        int zeros = 0;
        while (Bits(1) == 0) {
            if (overrun || ++zeros > 31) {
                overrun = true;
                return 0;
            }
        }
        return zeros ? ((1u << zeros) - 1) + Bits(zeros) : 0;
    }

    bool overrun = false;

private:
    std::vector<uint8_t> d_;
    size_t               pos_ = 0;
};

// The NAL payload minus its emulation_prevention_three_bytes (00 00 03 -> 00 00).
std::vector<uint8_t> ToRbsp(const uint8_t* p, size_t n) {
    std::vector<uint8_t> out;
    out.reserve(n);
    int zeros = 0;
    for (size_t i = 0; i < n; ++i) {
        if (zeros >= 2 && p[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = p[i] == 0 ? zeros + 1 : 0;
        out.push_back(p[i]);
    }
    return out;
}

}  // namespace

bool ParseHevcSps(const uint8_t* nal, size_t size, HevcSpsInfo& out) {
    if (size < 3 || (nal[0] & 0x80) || HevcNalType(nal[0]) != kHevcNalSps) return false;
    RbspReader r(ToRbsp(nal + 2, size - 2));
    out = {};
    r.Skip(4);  // sps_video_parameter_set_id
    const uint32_t max_sub_layers_minus1 = r.Bits(3);
    out.max_sub_layers     = static_cast<uint8_t>(max_sub_layers_minus1 + 1);
    out.temporal_id_nested = r.Bits(1) != 0;

    // profile_tier_level(1, sps_max_sub_layers_minus1)
    out.profile_space         = static_cast<uint8_t>(r.Bits(2));
    out.tier                  = static_cast<uint8_t>(r.Bits(1));
    out.profile_idc           = static_cast<uint8_t>(r.Bits(5));
    out.profile_compatibility = r.Bits(32);
    const uint64_t constraint_hi = r.Bits(16);  // separate statements: `|` doesn't order its reads
    const uint64_t constraint_lo = r.Bits(32);
    out.constraint_flags      = (constraint_hi << 32) | constraint_lo;
    out.level_idc             = static_cast<uint8_t>(r.Bits(8));
    bool profile_present[8] = {}, level_present[8] = {};
    for (uint32_t i = 0; i < max_sub_layers_minus1; ++i) {
        profile_present[i] = r.Bits(1) != 0;
        level_present[i]   = r.Bits(1) != 0;
    }
    if (max_sub_layers_minus1 > 0)
        for (uint32_t i = max_sub_layers_minus1; i < 8; ++i) r.Skip(2);  // reserved_zero_2bits
    for (uint32_t i = 0; i < max_sub_layers_minus1; ++i) {
        if (profile_present[i]) r.Skip(88);
        if (level_present[i]) r.Skip(8);
    }

    r.Ue();  // sps_seq_parameter_set_id
    const uint32_t chroma = r.Ue();
    if (chroma > 3) return false;
    out.chroma_format_idc = static_cast<uint8_t>(chroma);
    if (chroma == 3) r.Skip(1);  // separate_colour_plane_flag
    out.width  = r.Ue();
    out.height = r.Ue();
    if (r.Bits(1)) {  // conformance_window_flag
        for (int i = 0; i < 4; ++i) r.Ue();
    }
    const uint32_t luma = r.Ue(), chroma_depth = r.Ue();
    if (luma > 8 || chroma_depth > 8) return false;  // 16-bit is the most H.265 allows
    out.bit_depth_luma_minus8   = static_cast<uint8_t>(luma);
    out.bit_depth_chroma_minus8 = static_cast<uint8_t>(chroma_depth);
    return !r.overrun;
}

}  // namespace ombra
