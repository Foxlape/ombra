// Adapted from OBS Studio's plugins/obs-outputs/mp4-mux.c (tag 30.2.3), Copyright (C) 2024 Dennis
// Sädtler <dennis@obsproject.com>, GPL-2.0-or-later. The box-writing algorithm (ftyp/moov/mvhd/trak/mdia/
// minf/stbl/stsd/avc1/avcC/stts/stsc/stsz/stco/stss) is ported near-verbatim; the byte-writer
// helpers (write_box/write_box_size/write_fullbox and the s_wbNN big-endian primitives) mirror
// OBS's serializer.h/array-serializer.c, whose original author is Lain Bailey <lain@obsproject.com>
// under a permissive ISC-style notice.
//
// What's deliberately NOT ported: OBS's fragmented moof/traf/trun writer and its "soft remux"
// finalize step. That machinery exists because OBS writes an MP4 continuously while a recording is
// live, so a mid-recording crash must leave a recoverable file. Ombra's save path is different:
// the whole clip already exists, encoded, in the Ring (a save pins it and the mux reads it out one
// sample at a time), so there is no partial-write-during-capture window for the hybrid trick to
// protect. What OBS's soft-remux produces at finalization time — a plain, non-fragmented moov with
// full sample tables — is exactly what this file writes directly in one pass. Also not ported:
// chapter tracks and the mdta/QuickTime metadata boxes. Audio tracks and the audio edit list are
// Ombra's own.
#include "ombra/mux.h"
#include "ombra/brand.h"

#include "ombra/av1.h"
#include "ombra/die.h"
#include "ombra/log.h"
#include "ombra/util.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace ombra {

namespace {

// Mirrors OBS's array_output_write (array-serializer.c): writing at a position inside the
// existing buffer overwrites in place (extending if the write runs past the end); writing at or
// past the end appends. That's what lets write_box_size() go back and patch a box's size field
// after its contents are known, without needing a real seekable file handle.
class ByteWriter {
public:
    size_t Pos() const { return pos_; }
    void   Seek(size_t p) { pos_ = p; }

    void WriteBytes(const void* data, size_t n) {
        if (pos_ < buf_.size()) {
            const size_t new_size = pos_ + n;
            if (new_size > buf_.size()) buf_.resize(new_size);
            std::memcpy(buf_.data() + pos_, data, n);
        } else {
            buf_.insert(buf_.end(), static_cast<const uint8_t*>(data),
                        static_cast<const uint8_t*>(data) + n);
        }
        pos_ += n;
    }

    void W8(uint8_t v) { WriteBytes(&v, 1); }
    void WB16(uint16_t v) { uint8_t b[2] = {uint8_t(v >> 8), uint8_t(v)}; WriteBytes(b, 2); }
    void WB24(uint32_t v) { uint8_t b[3] = {uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}; WriteBytes(b, 3); }
    void WB32(uint32_t v) {
        uint8_t b[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
        WriteBytes(b, 4);
    }
    void WB64(uint64_t v) { WB32(uint32_t(v >> 32)); WB32(uint32_t(v)); }

    const std::vector<uint8_t>& Data() const { return buf_; }

private:
    std::vector<uint8_t> buf_;
    size_t                pos_ = 0;
};

// 4.2 Box header with size and char[4] name. Assumes size <= UINT32_MAX (largesize's 64-bit form
// isn't needed at clip lengths).
void WriteBox(ByteWriter& w, uint32_t size, const char name[4]) {
    w.WB32(size);
    w.WriteBytes(name, 4);
}

// Patches the box's 4-byte size field at `start` with (current pos - start); returns that size.
size_t WriteBoxSize(ByteWriter& w, size_t start) {
    const size_t end  = w.Pos();
    const size_t size = end - start;
    w.Seek(start);
    w.WB32(static_cast<uint32_t>(size));
    w.Seek(end);
    return size;
}

// 4.2 FullBox extended header: u8 version, u24 flags.
void WriteFullBox(ByteWriter& w, uint32_t size, const char name[4], uint8_t version, uint32_t flags) {
    WriteBox(w, size, name);
    w.W8(version);
    w.WB24(flags);
}

// ISO/IEC 14496-12 §8.2.2.1 unity transformation matrix.
constexpr int32_t kUnityMatrix[9] = {
    0x00010000, 0, 0,
    0, 0x00010000, 0,
    0, 0, 0x40000000,
};

// One Annex-B NAL's span within the source buffer (start code excluded, NAL header byte included).
struct NalSpan {
    size_t offset;
    size_t length;
};

// Scans Annex-B (3- or 4-byte start codes) for NAL boundaries. Safe against both lengths mixed in
// the same buffer — Encoder::SequenceParams() and NVENC's per-frame output both use 4-byte codes,
// but this doesn't assume that.
// First start code at or after `from`: returns where it begins and sets `len` (3, or 4 for
// 00 00 00 01), or returns `size` if there is none. memchr finds the 0x01 byte: a byte-at-a-time
// scan was most of the mux's CPU time on a 200 MB save.
size_t FindStartCode(const uint8_t* d, size_t size, size_t from, size_t& len) {
    size_t q = from + 2;
    while (q < size) {
        const void* hit = std::memchr(d + q, 1, size - q);
        if (!hit) break;
        q = static_cast<size_t>(static_cast<const uint8_t*>(hit) - d);
        if (d[q - 1] == 0 && d[q - 2] == 0) {
            if (q >= from + 3 && d[q - 3] == 0) {
                len = 4;
                return q - 3;
            }
            len = 3;
            return q - 2;
        }
        ++q;
    }
    len = 0;
    return size;
}

std::vector<NalSpan> SplitAnnexB(const uint8_t* data, size_t size) {
    std::vector<NalSpan> nals;
    size_t len = 0;
    size_t sc  = FindStartCode(data, size, 0, len);
    if (sc == size) return nals;
    size_t nal_start = sc + len;
    for (;;) {
        sc = FindStartCode(data, size, nal_start, len);
        if (sc == size) break;
        nals.push_back({nal_start, sc - nal_start});
        nal_start = sc + len;
    }
    if (nal_start < size) nals.push_back({nal_start, size - nal_start});
    return nals;
}

uint8_t NalType(const uint8_t* data, const NalSpan& n) { return data[n.offset] & 0x1F; }

// ISO/IEC 14496-12 §8.4.2: mdhd's language field packs a 3-letter ISO-639-2 code as 3x5 bits
// (bit 15 reserved as 0), each letter offset from 0x60. "und" -> 21956, which is the literal this
// file used to hardcode before per-track language became a thing. Falls back to "und" for
// anything that isn't exactly 3 lowercase ASCII letters.
uint16_t PackIso639Lang(const std::string& code) {
    auto valid = code.size() == 3 && code[0] >= 'a' && code[0] <= 'z' && code[1] >= 'a' &&
                 code[1] <= 'z' && code[2] >= 'a' && code[2] <= 'z';
    const std::string& c = valid ? code : std::string("und");
    return static_cast<uint16_t>(((c[0] - 0x60) << 10) | ((c[1] - 0x60) << 5) | (c[2] - 0x60));
}

}  // namespace

// ISO/IEC 14496-15 §5.2.4.1 AVCDecoderConfigurationRecord: one SPS + one PPS, 4-byte NAL lengths
// (matches the length prefixes ConvertAnnexBSample below writes into every sample). Exported in
// mux.h for mux_tests.cpp.
std::vector<uint8_t> BuildAvcC(const std::vector<uint8_t>& sps_pps_annexb) {
    auto nals = SplitAnnexB(sps_pps_annexb.data(), sps_pps_annexb.size());
    const NalSpan* sps = nullptr;
    const NalSpan* pps = nullptr;
    for (const auto& n : nals) {
        const uint8_t t = NalType(sps_pps_annexb.data(), n);
        if (t == 7 && !sps) sps = &n;
        else if (t == 8 && !pps) pps = &n;
    }
    // An empty result fails the save (MuxWriteMp4), never the process: a trim reads this from a
    // file on disk, and a die() here would also take down a resident engine mid-save.
    if (!sps || !pps) {
        Log::Error("mux: codec header did not contain both an SPS and a PPS NAL");
        return {};
    }
    // profile_idc/constraint_flags/level_idc live at sps_data[1..3]; a malformed or truncated SPS
    // NAL (e.g. consecutive Annex-B start codes producing a zero-length span) would read past its
    // own declared length here.
    if (sps->length < 4) {
        Log::Error("mux: SPS NAL is too short to contain a profile/level");
        return {};
    }

    const uint8_t* sps_data = sps_pps_annexb.data() + sps->offset;

    std::vector<uint8_t> out;
    out.push_back(1);                // configurationVersion
    out.push_back(sps_data[1]);      // AVCProfileIndication
    out.push_back(sps_data[2]);      // profile_compatibility
    out.push_back(sps_data[3]);      // AVCLevelIndication
    out.push_back(0xFF);             // reserved(6)=111111, lengthSizeMinusOne(2)=3 (4-byte lengths)
    out.push_back(0xE1);             // reserved(3)=111, numOfSequenceParameterSets(5)=1
    out.push_back(uint8_t(sps->length >> 8));
    out.push_back(uint8_t(sps->length));
    out.insert(out.end(), sps_pps_annexb.begin() + sps->offset, sps_pps_annexb.begin() + sps->offset + sps->length);
    out.push_back(1);                // numOfPictureParameterSets
    out.push_back(uint8_t(pps->length >> 8));
    out.push_back(uint8_t(pps->length));
    out.insert(out.end(), sps_pps_annexb.begin() + pps->offset, sps_pps_annexb.begin() + pps->offset + pps->length);
    return out;
}

namespace {

// HEVC NAL unit types (ITU-T H.265 Table 7-1) the muxer handles specially.
constexpr uint8_t kHevcVps = 32, kHevcSps = 33, kHevcPps = 34, kHevcAud = 35;
uint8_t HevcNalType(const uint8_t* data, const NalSpan& n) { return (data[n.offset] >> 1) & 0x3F; }

// MSB-first reader over an RBSP (emulation prevention bytes already removed), with Exp-Golomb.
class BitReader {
public:
    BitReader(const std::vector<uint8_t>& d, size_t bit) : d_(d), bit_(bit) {}
    bool     Ok() const { return bit_ <= d_.size() * 8; }
    uint32_t Bits(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i, ++bit_)
            v = (v << 1) | (bit_ < d_.size() * 8 ? (d_[bit_ / 8] >> (7 - bit_ % 8)) & 1u : 0u);
        return v;
    }
    void     Skip(size_t n) { bit_ += n; }
    uint32_t Ue() {
        int zeros = 0;
        while (Ok() && Bits(1) == 0 && zeros < 32) ++zeros;
        return zeros ? ((1u << zeros) - 1 + Bits(zeros)) : 0;
    }

private:
    const std::vector<uint8_t>& d_;
    size_t                      bit_;
};

// The NAL's payload with its 2-byte header and every emulation prevention byte (00 00 03) removed.
std::vector<uint8_t> HevcRbsp(const uint8_t* nal, size_t len) {
    std::vector<uint8_t> out;
    out.reserve(len);
    int zeros = 0;
    for (size_t i = 2; i < len; ++i) {
        if (zeros >= 2 && nal[i] == 3) { zeros = 0; continue; }
        zeros = nal[i] == 0 ? zeros + 1 : 0;
        out.push_back(nal[i]);
    }
    return out;
}

}  // namespace

// ISO/IEC 14496-15 §8.3.3.1 HEVCDecoderConfigurationRecord from NVENC's Annex-B VPS+SPS+PPS: the
// profile, tier and level copied from the SPS's profile_tier_level, chroma format and bit depths
// parsed after it, one array each of VPS, SPS and PPS, 4-byte NAL lengths.
std::vector<uint8_t> BuildHvcC(const std::vector<uint8_t>& vps_sps_pps_annexb) {
    const auto nals = SplitAnnexB(vps_sps_pps_annexb.data(), vps_sps_pps_annexb.size());
    const uint8_t* data = vps_sps_pps_annexb.data();
    const NalSpan* sets[3] = {nullptr, nullptr, nullptr};  // VPS, SPS, PPS
    for (const auto& n : nals) {
        if (n.length < 2) continue;
        const uint8_t t = HevcNalType(data, n);
        if (t >= kHevcVps && t <= kHevcPps && !sets[t - kHevcVps]) sets[t - kHevcVps] = &n;
    }
    if (!sets[0] || !sets[1] || !sets[2]) {
        Log::Error("mux: HEVC codec header did not contain a VPS, an SPS and a PPS");
        return {};
    }
    const std::vector<uint8_t> sps = HevcRbsp(data + sets[1]->offset, sets[1]->length);
    if (sps.size() < 13) {
        Log::Error("mux: HEVC SPS is too short to contain a profile/tier/level");
        return {};
    }
    const uint32_t max_sub_layers_minus1 = (sps[0] >> 1) & 7;
    const bool     temporal_id_nested    = sps[0] & 1;

    // Past the general profile_tier_level (12 bytes after the first): sub-layers, then the fields
    // hvcC repeats.
    BitReader br(sps, 13 * 8);
    std::vector<bool> profile_present(max_sub_layers_minus1), level_present(max_sub_layers_minus1);
    for (uint32_t i = 0; i < max_sub_layers_minus1; ++i) {
        profile_present[i] = br.Bits(1);
        level_present[i]   = br.Bits(1);
    }
    if (max_sub_layers_minus1 > 0) br.Skip(2 * (8 - max_sub_layers_minus1));
    for (uint32_t i = 0; i < max_sub_layers_minus1; ++i) {
        if (profile_present[i]) br.Skip(88);
        if (level_present[i]) br.Skip(8);
    }
    br.Ue();  // sps_seq_parameter_set_id
    const uint32_t chroma_format_idc = br.Ue();
    if (chroma_format_idc == 3) br.Skip(1);  // separate_colour_plane_flag
    br.Ue();                                  // pic_width_in_luma_samples
    br.Ue();                                  // pic_height_in_luma_samples
    if (br.Bits(1)) { br.Ue(); br.Ue(); br.Ue(); br.Ue(); }  // conformance window
    const uint32_t bit_depth_luma   = br.Ue();
    const uint32_t bit_depth_chroma = br.Ue();
    if (!br.Ok() || chroma_format_idc > 3 || bit_depth_luma > 7 || bit_depth_chroma > 7) {
        Log::Error("mux: HEVC SPS did not parse");
        return {};
    }

    std::vector<uint8_t> out;
    out.push_back(1);                                    // configurationVersion
    out.insert(out.end(), sps.begin() + 1, sps.begin() + 13);  // profile/tier/level, as the SPS has them
    out.push_back(0xF0);                                 // reserved(4), min_spatial_segmentation_idc = 0
    out.push_back(0x00);
    out.push_back(0xFC);                                 // reserved(6), parallelismType = 0 (unknown)
    out.push_back(uint8_t(0xFC | chroma_format_idc));
    out.push_back(uint8_t(0xF8 | bit_depth_luma));
    out.push_back(uint8_t(0xF8 | bit_depth_chroma));
    out.push_back(0);                                    // avgFrameRate = 0 (unspecified)
    out.push_back(0);
    // constantFrameRate(2) = 0, numTemporalLayers(3), temporalIdNested(1), lengthSizeMinusOne(2) = 3
    out.push_back(uint8_t((((max_sub_layers_minus1 + 1) & 7) << 3) | (temporal_id_nested ? 4 : 0) | 3));
    out.push_back(3);                                    // numOfArrays
    for (const NalSpan* n : sets) {
        out.push_back(uint8_t(0x80 | HevcNalType(data, *n)));  // array_completeness = 1
        out.push_back(0);
        out.push_back(1);                                // numNalus
        out.push_back(uint8_t(n->length >> 8));
        out.push_back(uint8_t(n->length));
        out.insert(out.end(), data + n->offset, data + n->offset + n->length);
    }
    return out;
}

// Converts one AU's Annex-B NALs into length-prefixed form for the mdat, at mux time
// (ring.h's contract stays a raw-Annex-B byte store). Drops SPS/PPS NALs:
// NVENC's repeatSPSPPS=1 puts them in-band on every IDR (encoder.h), but avcC above already
// carries them once; duplicating them into every keyframe sample is non-standard and some strict
// parsers reject it. Everything else (slice data, SEI, AUD if present) passes through unchanged.
void ConvertAnnexBSample(const std::vector<uint8_t>& annexb, std::vector<uint8_t>& out) {
    auto nals = SplitAnnexB(annexb.data(), annexb.size());
    for (const auto& n : nals) {
        const uint8_t t = NalType(annexb.data(), n);
        if (t == 7 || t == 8) continue;  // SPS / PPS
        uint8_t len_be[4] = {
            uint8_t(n.length >> 24), uint8_t(n.length >> 16), uint8_t(n.length >> 8), uint8_t(n.length),
        };
        out.insert(out.end(), len_be, len_be + 4);
        out.insert(out.end(), annexb.begin() + n.offset, annexb.begin() + n.offset + n.length);
    }
}

namespace {

// --- moov box tree, video-only, single track, non-fragmented -----------------------------------

struct TrackTiming {
    uint32_t              timescale = 0;  // == fps: one CFR tick is exactly one timescale unit
    uint64_t              duration  = 0;  // total ticks
    std::vector<uint32_t> sample_sizes;
    std::vector<uint32_t> sync_samples;   // 1-indexed sample numbers that are keyframes
    struct DeltaRun { uint32_t count, delta; };
    std::vector<DeltaRun> deltas;         // run-length compressed, per 8.6.1.2
    uint64_t               mdat_data_offset = 0;  // absolute file offset of first sample byte
    uint64_t               total_sample_bytes = 0;
    // Several chunks (Mp4StreamWriter): each one's file offset and sample count. Empty: one chunk
    // at mdat_data_offset holding every sample, the clip mux's layout.
    std::vector<uint64_t>  chunk_offsets;
    std::vector<uint32_t>  chunk_samples;
};

// 12.1.3 Visual Sample Entry (shared header all codec-specific sample entries start with).
void WriteVisualSampleEntry(ByteWriter& w, uint32_t width, uint32_t height) {
    for (int i = 0; i < 6; ++i) w.W8(0);  // reserved
    w.WB16(1);                            // data_reference_index

    w.WB16(0); w.WB16(0);                 // pre_defined, reserved
    w.WB32(0); w.WB32(0); w.WB32(0);      // pre_defined[3]
    w.WB16(uint16_t(width));
    w.WB16(uint16_t(height));
    w.WB32(0x00480000);                   // horizresolution 72dpi
    w.WB32(0x00480000);                   // vertresolution 72dpi
    w.WB32(0);                            // reserved
    w.WB16(1);                            // frame_count

    uint8_t compressor_name[32] = {0};    // pascal string, we leave it empty (length byte 0)
    w.WriteBytes(compressor_name, sizeof(compressor_name));

    w.WB16(0x0018);  // depth
    w.WB16(0xFFFF);  // pre_defined = -1
}

// 12.1.5 Colour information. Hardcoded to bt709 limited range: matches the VUI Encoder::Open()
// bakes into the SPS itself — this box is a second, MP4-level copy of the
// same signal for players that read colr instead of parsing the SPS's VUI.
void WriteColr(ByteWriter& w) {
    WriteBox(w, 19, "colr");
    w.WriteBytes("nclx", 4);
    w.WB16(1);  // colour_primaries = BT.709
    w.WB16(1);  // transfer_characteristics = BT.709
    w.WB16(1);  // matrix_coefficients = BT.709
    w.W8(0);    // full_range_flag = 0 (tv/limited) + 7 reserved bits
}

void WritePasp(ByteWriter& w) {
    WriteBox(w, 16, "pasp");
    w.WB32(1);  // hSpacing
    w.WB32(1);  // vSpacing
}

// The codec-specific half of the video sample entry: ISO/IEC 14496-15 §5.4.2.1 AVCSampleEntry
// ('avc1' + 'avcC') or AV1-ISOBMFF §2.2 AV1SampleEntry ('av01' + 'av1C'). Both carry colr and pasp.
struct VideoEntry {
    const char*          fourcc;
    const char*          config_box;
    std::vector<uint8_t> config;
    MuxPicture           picture;  // resolved: never 0, at most the coded size
};

// 12.1.4 Clean aperture: the top-left `pic_w` x `pic_h` of the coded picture. The offsets are from
// the coded picture's centre, in halves so an odd difference stays exact.
void WriteClap(ByteWriter& w, uint32_t width, uint32_t height, MuxPicture pic) {
    WriteBox(w, 40, "clap");
    w.WB32(pic.width);  w.WB32(1);
    w.WB32(pic.height); w.WB32(1);
    w.WB32(static_cast<uint32_t>(static_cast<int32_t>(pic.width) - static_cast<int32_t>(width)));   w.WB32(2);
    w.WB32(static_cast<uint32_t>(static_cast<int32_t>(pic.height) - static_cast<int32_t>(height))); w.WB32(2);
}

void WriteVideoSampleEntry(ByteWriter& w, uint32_t width, uint32_t height, const VideoEntry& entry) {
    const size_t start = w.Pos();
    WriteBox(w, 0, entry.fourcc);
    WriteVisualSampleEntry(w, width, height);
    WriteBox(w, static_cast<uint32_t>(entry.config.size() + 8), entry.config_box);
    w.WriteBytes(entry.config.data(), entry.config.size());
    WriteColr(w);
    if (entry.picture.width != width || entry.picture.height != height) WriteClap(w, width, height, entry.picture);
    WritePasp(w);
    WriteBoxSize(w, start);
}

void WriteStsd(ByteWriter& w, uint32_t width, uint32_t height, const VideoEntry& entry) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "stsd", 0, 0);
    w.WB32(1);  // entry_count
    WriteVideoSampleEntry(w, width, height, entry);
    WriteBoxSize(w, start);
}

// 8.6.1.2 Decoding Time to Sample Box.
void WriteStts(ByteWriter& w, const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "stts", 0, 0);
    w.WB32(static_cast<uint32_t>(t.deltas.size()));
    for (const auto& d : t.deltas) { w.WB32(d.count); w.WB32(d.delta); }
    WriteBoxSize(w, start);
}

// 8.6.2 Sync Sample Box (keyframes).
void WriteStss(ByteWriter& w, const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "stss", 0, 0);
    w.WB32(static_cast<uint32_t>(t.sync_samples.size()));
    for (uint32_t s : t.sync_samples) w.WB32(s);
    WriteBoxSize(w, start);
}

// 8.7.4 Sample To Chunk Box — one chunk holds every sample (no interleaving to do with a single
// video-only track), so this is always a single-entry table.
void WriteStsc(ByteWriter& w, const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "stsc", 0, 0);
    if (!t.chunk_offsets.empty()) {
        // One entry per run of chunks with the same sample count (first_chunk is 1-indexed).
        struct Run { uint32_t first_chunk, samples; };
        std::vector<Run> runs;
        for (size_t c = 0; c < t.chunk_samples.size(); ++c)
            if (runs.empty() || runs.back().samples != t.chunk_samples[c])
                runs.push_back({static_cast<uint32_t>(c + 1), t.chunk_samples[c]});
        w.WB32(static_cast<uint32_t>(runs.size()));
        for (const Run& r : runs) { w.WB32(r.first_chunk); w.WB32(r.samples); w.WB32(1); }
        WriteBoxSize(w, start);
        return;
    }
    w.WB32(1);  // entry_count
    w.WB32(1);  // first_chunk
    w.WB32(static_cast<uint32_t>(t.sample_sizes.size()));  // samples_per_chunk
    w.WB32(1);  // sample_description_index
    WriteBoxSize(w, start);
}

// 8.7.3 Sample Size Box.
void WriteStsz(ByteWriter& w, const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "stsz", 0, 0);
    w.WB32(0);  // sample_size = 0 -> explicit per-sample table follows
    w.WB32(static_cast<uint32_t>(t.sample_sizes.size()));
    for (uint32_t sz : t.sample_sizes) w.WB32(sz);
    WriteBoxSize(w, start);
}

// 8.7.5 Chunk Offset Box; co64 once the chunk starts past 4 GB.
void WriteStco(ByteWriter& w, const TrackTiming& t) {
    const size_t start = w.Pos();
    if (!t.chunk_offsets.empty()) {
        const bool wide = t.chunk_offsets.back() > UINT32_MAX;  // ascending: the last is the largest
        WriteFullBox(w, 0, wide ? "co64" : "stco", 0, 0);
        w.WB32(static_cast<uint32_t>(t.chunk_offsets.size()));
        for (uint64_t off : t.chunk_offsets) {
            if (wide) w.WB64(off);
            else w.WB32(static_cast<uint32_t>(off));
        }
        WriteBoxSize(w, start);
        return;
    }
    const bool   wide  = t.mdat_data_offset > UINT32_MAX;
    WriteFullBox(w, 0, wide ? "co64" : "stco", 0, 0);
    w.WB32(1);  // entry_count — one chunk
    if (wide) w.WB64(t.mdat_data_offset);
    else w.WB32(static_cast<uint32_t>(t.mdat_data_offset));
    WriteBoxSize(w, start);
}

void WriteStbl(ByteWriter& w, uint32_t width, uint32_t height, const VideoEntry& entry,
               const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "stbl");
    WriteStsd(w, width, height, entry);
    WriteStts(w, t);
    WriteStss(w, t);
    WriteStsc(w, t);
    WriteStsz(w, t);
    WriteStco(w, t);
    WriteBoxSize(w, start);
}

void WriteUrl(ByteWriter& w) { WriteFullBox(w, 12, "url ", 0, 1); }  // flag 1: data is in this file

void WriteDref(ByteWriter& w) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "dref", 0, 0);
    w.WB32(1);  // entry_count
    WriteUrl(w);
    WriteBoxSize(w, start);
}

void WriteDinf(ByteWriter& w) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "dinf");
    WriteDref(w);
    WriteBoxSize(w, start);
}

void WriteVmhd(ByteWriter& w) {
    WriteFullBox(w, 20, "vmhd", 0, 1);
    w.WB16(0); w.WB16(0); w.WB16(0); w.WB16(0);  // graphicsmode, opcolor r/g/b
}

void WriteMinf(ByteWriter& w, uint32_t width, uint32_t height, const VideoEntry& entry,
               const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "minf");
    WriteVmhd(w);
    WriteDinf(w);
    WriteStbl(w, width, height, entry, t);
    WriteBoxSize(w, start);
}

void WriteHdlr(ByteWriter& w) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "hdlr", 0, 0);
    w.WB32(0);
    w.WriteBytes("vide", 4);
    w.WB32(0); w.WB32(0); w.WB32(0);
    static const char kName[] = OMBRA_PRODUCT_NAME " Video Handler";
    w.WriteBytes(kName, sizeof(kName));  // includes NUL terminator
    WriteBoxSize(w, start);
}

// 8.4.2 Media Header Box. `lang_packed` defaults to "und" (21956) — see PackIso639Lang.
void WriteMdhd(ByteWriter& w, uint64_t creation_time, const TrackTiming& t, uint16_t lang_packed = 21956) {
    WriteFullBox(w, 32, "mdhd", 0, 0);
    w.WB32(static_cast<uint32_t>(creation_time));
    w.WB32(static_cast<uint32_t>(creation_time));
    w.WB32(t.timescale);
    w.WB32(static_cast<uint32_t>(t.duration));
    w.WB16(lang_packed);
    w.WB16(0);       // pre_defined
}

void WriteMdia(ByteWriter& w, uint64_t creation_time, uint32_t width, uint32_t height,
               const VideoEntry& entry, const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "mdia");
    WriteMdhd(w, creation_time, t);
    WriteHdlr(w);
    WriteMinf(w, width, height, entry, t);
    WriteBoxSize(w, start);
}

// 8.3.2 Track Header Box.
void WriteTkhd(ByteWriter& w, uint64_t creation_time, uint32_t width, uint32_t height,
               uint64_t movie_duration_ms) {
    WriteFullBox(w, 92, "tkhd", 0, /*flags=*/0x1 | 0x2);  // enabled | in movie
    w.WB32(static_cast<uint32_t>(creation_time));
    w.WB32(static_cast<uint32_t>(creation_time));
    w.WB32(1);  // track_id
    w.WB32(0);  // reserved
    w.WB32(static_cast<uint32_t>(movie_duration_ms));
    w.WB32(0); w.WB32(0);  // reserved[2]
    w.WB16(0);              // layer
    w.WB16(0);              // alternate_group
    w.WB16(0);              // volume (video track)
    w.WB16(0);              // reserved
    for (int32_t v : kUnityMatrix) w.WB32(static_cast<uint32_t>(v));
    w.WB32(width << 16);
    w.WB32(height << 16);
}

void WriteTrak(ByteWriter& w, uint64_t creation_time, uint32_t width, uint32_t height,
               const VideoEntry& entry, const TrackTiming& t, uint64_t movie_duration_ms) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "trak");
    // The display size: the clean aperture where there is one.
    WriteTkhd(w, creation_time, entry.picture.width, entry.picture.height, movie_duration_ms);
    WriteMdia(w, creation_time, width, height, entry, t);
    WriteBoxSize(w, start);
}

// --- audio (mp4a/esds) box tree -----------------------------------------------------------------

// MPEG-4 "expandable class length" (ISO/IEC 14496-1 §8.3.3): high bit = continuation, low 7 bits
// = value. Every length esds writes here is well under 128 (ASC is 2 bytes; the largest is the
// outer ES_Descriptor at ~25 bytes), so a single terminal byte always suffices — dies rather than
// silently truncating if that ever isn't true (e.g. an ASC with SBR/PS extension data, which this
// project's AAC-LC-only encoder never produces, but a future encoder change might).
void WriteDescLen(ByteWriter& w, uint32_t len) {
    if (len >= 0x80)
        die("mux: esds descriptor length needs multi-byte encoding — not implemented (AAC-LC's "
            "ASC and this file's fixed descriptor fields were assumed to always fit in 7 bits)");
    w.W8(static_cast<uint8_t>(len));
}

// ISO/IEC 14496-14 §5.6 ES Descriptor box, carrying the AudioSpecificConfig AacEncoder::Open()
// already verified is raw (not ADTS-wrapped) and MF-negotiated for AAC-LC.
void WriteEsds(ByteWriter& w, const std::vector<uint8_t>& asc, uint32_t bitrate_bps) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "esds", 0, 0);

    const uint32_t dec_specific_len = static_cast<uint32_t>(asc.size());
    const uint32_t dec_config_len = 1 /*objectTypeIndication*/ + 1 /*streamType+flags byte*/ +
                                     3 /*bufferSizeDB*/ + 4 /*maxBitrate*/ + 4 /*avgBitrate*/ +
                                     2 /*DecSpecificInfo tag+len*/ + dec_specific_len;
    const uint32_t es_descr_len = 2 /*ES_ID*/ + 1 /*flags*/ +
                                   2 /*DecoderConfigDescr tag+len*/ + dec_config_len +
                                   2 /*SLConfigDescr tag+len*/ + 1 /*SLConfig data*/;

    w.W8(0x03);  // ES_DescrTag
    WriteDescLen(w, es_descr_len);
    w.WB16(0);   // ES_ID (unused when embedded in an MP4 sample entry)
    w.W8(0);     // streamDependenceFlag(1)=0, URL_Flag(1)=0, OCRstreamFlag(1)=0, streamPriority(5)=0

    w.W8(0x04);  // DecoderConfigDescrTag
    WriteDescLen(w, dec_config_len);
    w.W8(0x40);  // objectTypeIndication: MPEG-4 Audio (AAC)
    w.W8(0x15);  // streamType(6)=0x05 (audio)<<2 | upStream(1)=0<<1 | reserved(1)=1
    w.WB24(0);   // bufferSizeDB — informative only; 0 is a common, accepted muxer default
    w.WB32(bitrate_bps);  // maxBitrate
    w.WB32(bitrate_bps);  // avgBitrate — this project doesn't do true VBR AAC, so max==avg

    w.W8(0x05);  // DecSpecificInfoTag
    WriteDescLen(w, dec_specific_len);
    w.WriteBytes(asc.data(), asc.size());

    w.W8(0x06);  // SLConfigDescrTag
    WriteDescLen(w, 1);
    w.W8(0x02);  // predefined = 0x02 (reserved for use in MP4 files)

    WriteBoxSize(w, start);
}

// ISO/IEC 14496-14 §5.6.1 AudioSampleEntry ('mp4a'), built on 14496-12 §12.2.3's base layout.
void WriteMp4a(ByteWriter& w, uint32_t sample_rate, const std::vector<uint8_t>& asc, uint32_t bitrate_bps) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "mp4a");
    for (int i = 0; i < 6; ++i) w.W8(0);  // reserved (SampleEntry base)
    w.WB16(1);                             // data_reference_index
    w.WB32(0); w.WB32(0);                  // reserved[2] (AudioSampleEntry)
    w.WB16(2);                             // channelcount — stereo throughout
    w.WB16(16);                            // samplesize — matches PcmRing's s16 storage
    w.WB16(0);                             // pre_defined
    w.WB16(0);                             // reserved
    w.WB32(sample_rate << 16);             // samplerate, 16.16 fixed point
    WriteEsds(w, asc, bitrate_bps);
    WriteBoxSize(w, start);
}

void WriteStsdAudio(ByteWriter& w, uint32_t sample_rate, const std::vector<uint8_t>& asc, uint32_t bitrate_bps) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "stsd", 0, 0);
    w.WB32(1);  // entry_count
    WriteMp4a(w, sample_rate, asc, bitrate_bps);
    WriteBoxSize(w, start);
}

// Audio's stbl omits stss (8.6.2) entirely — its absence means every sample is a random access
// point, which is true for AAC (no analog to H.264's IDR/non-IDR distinction). stts/stsc/stsz/
// stco are the same box shapes as video's, reused as-is against an audio-flavored TrackTiming.
void WriteStblAudio(ByteWriter& w, uint32_t sample_rate, const std::vector<uint8_t>& asc,
                    uint32_t bitrate_bps, const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "stbl");
    WriteStsdAudio(w, sample_rate, asc, bitrate_bps);
    WriteStts(w, t);
    WriteStsc(w, t);
    WriteStsz(w, t);
    WriteStco(w, t);
    WriteBoxSize(w, start);
}

// 8.4.5.2 Sound Media Header Box — audio's analog to WriteVmhd.
void WriteSmhd(ByteWriter& w) {
    WriteFullBox(w, 16, "smhd", 0, 0);
    w.WB16(0);  // balance (centered)
    w.WB16(0);  // reserved
}

void WriteMinfAudio(ByteWriter& w, uint32_t sample_rate, const std::vector<uint8_t>& asc,
                    uint32_t bitrate_bps, const TrackTiming& t) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "minf");
    WriteSmhd(w);
    WriteDinf(w);
    WriteStblAudio(w, sample_rate, asc, bitrate_bps, t);
    WriteBoxSize(w, start);
}

// `name` becomes the track's handler_name — what Premiere/Resolve/Vegas actually display for an
// audio track. This is not cosmetic, do not skip.
void WriteHdlrAudio(ByteWriter& w, const std::string& name) {
    const size_t start = w.Pos();
    WriteFullBox(w, 0, "hdlr", 0, 0);
    w.WB32(0);
    w.WriteBytes("soun", 4);
    w.WB32(0); w.WB32(0); w.WB32(0);
    w.WriteBytes(name.c_str(), name.size() + 1);  // pascal-less cstring, NUL included
    WriteBoxSize(w, start);
}

// WriteMdhd (8.4.2) is reused unchanged for audio — its `timescale`/`duration` come from the
// TrackTiming passed in, which the caller sets to the audio sample rate, not fps.
void WriteMdiaAudio(ByteWriter& w, uint64_t creation_time, uint32_t sample_rate,
                    const std::vector<uint8_t>& asc, uint32_t bitrate_bps, const TrackTiming& t,
                    const std::string& name, uint16_t lang_packed) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "mdia");
    WriteMdhd(w, creation_time, t, lang_packed);
    WriteHdlrAudio(w, name);
    WriteMinfAudio(w, sample_rate, asc, bitrate_bps, t);
    WriteBoxSize(w, start);
}

void WriteTkhdAudio(ByteWriter& w, uint64_t creation_time, uint32_t track_id, uint64_t movie_duration_ms) {
    WriteFullBox(w, 92, "tkhd", 0, /*flags=*/0x1 | 0x2);  // enabled | in movie
    w.WB32(static_cast<uint32_t>(creation_time));
    w.WB32(static_cast<uint32_t>(creation_time));
    w.WB32(track_id);
    w.WB32(0);  // reserved
    w.WB32(static_cast<uint32_t>(movie_duration_ms));
    w.WB32(0); w.WB32(0);   // reserved[2]
    w.WB16(0);               // layer
    w.WB16(0);               // alternate_group
    w.WB16(0x0100);          // volume 1.0 — audio track, unlike video's 0
    w.WB16(0);                // reserved
    for (int32_t v : kUnityMatrix) w.WB32(static_cast<uint32_t>(v));
    w.WB32(0);  // width = 0 for a non-visual track
    w.WB32(0);  // height = 0 for a non-visual track
}

// 8.6.5 Edit List: the track plays from `media_time` samples into its media, for
// `segment_duration_ms`. One edit, rate 1.
void WriteEdts(ByteWriter& w, uint64_t segment_duration_ms, uint32_t media_time) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "edts");
    WriteFullBox(w, 28, "elst", 0, 0);
    w.WB32(1);  // entry_count
    w.WB32(static_cast<uint32_t>(segment_duration_ms));
    w.WB32(media_time);
    w.WB16(1);  // media_rate_integer
    w.WB16(0);  // media_rate_fraction
    WriteBoxSize(w, start);
}

void WriteTrakAudio(ByteWriter& w, uint64_t creation_time, uint32_t track_id, uint32_t sample_rate,
                    const std::vector<uint8_t>& asc, uint32_t bitrate_bps, const TrackTiming& t,
                    uint64_t movie_duration_ms, const std::string& name, uint16_t lang_packed,
                    uint32_t skip_samples) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "trak");
    WriteTkhdAudio(w, creation_time, track_id, movie_duration_ms);
    if (skip_samples > 0) {
        const uint64_t played = t.duration > skip_samples ? t.duration - skip_samples : 0;
        WriteEdts(w, t.timescale ? played * 1000 / t.timescale : 0, skip_samples);
    }
    WriteMdiaAudio(w, creation_time, sample_rate, asc, bitrate_bps, t, name, lang_packed);
    WriteBoxSize(w, start);
}

// 8.2.2 Movie Header Box.
void WriteMvhd(ByteWriter& w, uint64_t creation_time, uint64_t movie_duration_ms, uint32_t next_track_id) {
    WriteFullBox(w, 108, "mvhd", 0, 0);
    w.WB32(static_cast<uint32_t>(creation_time));
    w.WB32(static_cast<uint32_t>(creation_time));
    w.WB32(1000);  // movie timescale: milliseconds
    w.WB32(static_cast<uint32_t>(movie_duration_ms));
    w.WB32(0x00010000);  // rate 1.0
    w.WB16(0x0100);       // volume 1.0
    w.WB16(0); w.WB32(0); w.WB32(0);  // reserved
    for (int32_t v : kUnityMatrix) w.WB32(static_cast<uint32_t>(v));
    for (int i = 0; i < 6; ++i) w.WB32(0);  // pre_defined[6]
    w.WB32(next_track_id);
}

void WriteFtyp(ByteWriter& w, VideoCodec codec) {
    const size_t start = w.Pos();
    WriteBox(w, 0, "ftyp");
    w.WriteBytes("isom", 4);  // major_brand
    w.WB32(512);               // minor_version
    w.WriteBytes("isom", 4);
    w.WriteBytes("iso2", 4);
    w.WriteBytes(codec == VideoCodec::AV1 ? "av01" : codec == VideoCodec::HEVC ? "hvc1" : "avc1", 4);
    w.WriteBytes("mp41", 4);
    WriteBoxSize(w, start);
}

// Empty `audio` is a video-only file (the default when a save has
// no audio ring or the audio window came up empty). Each entry's TrackTiming's timescale is that
// track's own sample rate, not fps — WriteMdhd (reused for every track) doesn't care which.
struct AudioMoovParams {
    uint32_t                    sample_rate = 48000;
    const std::vector<uint8_t>* asc = nullptr;
    uint32_t                    bitrate_bps = 0;
    const TrackTiming*          timing = nullptr;
    std::string                 name;
    uint16_t                    lang_packed = 21956;  // "und"
    uint32_t                    skip_samples = 0;     // MuxAudioTrack::skip_samples
};

// Nero's chapter list (moov/udta/chpl), the one VLC, mpv, MPC-HC and ffmpeg all read: start times in
// 100 ns units, at most 255 chapters, titles up to 255 bytes of UTF-8.
void WriteChapters(ByteWriter& w, const std::vector<MuxChapter>& chapters) {
    const size_t udta = w.Pos();
    WriteBox(w, 0, "udta");
    const size_t chpl = w.Pos();
    WriteFullBox(w, 0, "chpl", 1, 0);
    w.WB32(0);  // reserved
    const size_t count = (std::min)(chapters.size(), size_t{255});
    w.W8(static_cast<uint8_t>(count));
    for (size_t i = 0; i < count; ++i) {
        w.WB64(static_cast<uint64_t>(std::llround((std::max)(0.0, chapters[i].seconds) * 1e7)));
        const size_t len = (std::min)(chapters[i].title.size(), size_t{255});
        w.W8(static_cast<uint8_t>(len));
        w.WriteBytes(chapters[i].title.data(), len);
    }
    WriteBoxSize(w, chpl);
    WriteBoxSize(w, udta);
}

void WriteMoov(ByteWriter& w, uint64_t creation_time, uint32_t width, uint32_t height,
               const VideoEntry& entry, const TrackTiming& video_t,
               const std::vector<AudioMoovParams>& audio, const std::vector<MuxChapter>* chapters = nullptr) {
    auto duration_ms = [](const TrackTiming& t) {
        return t.timescale ? (t.duration * 1000 / t.timescale) : 0;
    };
    uint64_t movie_duration_ms = duration_ms(video_t);
    for (const auto& a : audio) {
        TrackTiming played = *a.timing;
        played.duration    = played.duration > a.skip_samples ? played.duration - a.skip_samples : 0;
        movie_duration_ms  = (std::max)(movie_duration_ms, duration_ms(played));
    }

    const size_t start = w.Pos();
    WriteBox(w, 0, "moov");
    WriteMvhd(w, creation_time, movie_duration_ms, static_cast<uint32_t>(2 + audio.size()));
    WriteTrak(w, creation_time, width, height, entry, video_t, movie_duration_ms);
    for (size_t i = 0; i < audio.size(); ++i) {
        const auto& a = audio[i];
        WriteTrakAudio(w, creation_time, /*track_id=*/static_cast<uint32_t>(2 + i), a.sample_rate,
                       *a.asc, a.bitrate_bps, *a.timing, movie_duration_ms, a.name, a.lang_packed,
                       a.skip_samples);
    }
    if (chapters && !chapters->empty()) WriteChapters(w, *chapters);
    WriteBoxSize(w, start);
}

// The mdat goes straight to disk through this in large writes; only ftyp and moov (small) are
// built in memory. Building the whole file in a vector first held the clip twice (the AU copies
// plus the file image) and spent its time growing and copying that vector.
class Mp4FileSink {
public:
    explicit Mp4FileSink(const std::wstring& path) : path_(path) {
        if (path.empty()) return;  // no file (Mp4StreamWriter::Recover's tables-only Impl)
        handle_ = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        ok_ = handle_ != INVALID_HANDLE_VALUE;
        if (ok_) buf_.reserve(kBufferBytes);
    }
    // An existing file, cut to `resume_at` bytes and appended to from there (a recovered recording).
    Mp4FileSink(const std::wstring& path, uint64_t resume_at) : path_(path) {
        handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
        ok_ = handle_ != INVALID_HANDLE_VALUE && SeekTo(resume_at) && SetEndOfFile(handle_);
        flushed_ = resume_at;
        if (ok_) buf_.reserve(kBufferBytes);
    }
    ~Mp4FileSink() {
        const bool created = handle_ != INVALID_HANDLE_VALUE;
        if (created) CloseHandle(handle_);
        if (created && !ok_ && !keep_) DeleteFileW(path_.c_str());  // no half-written clip left behind
    }
    Mp4FileSink(const Mp4FileSink&) = delete;
    Mp4FileSink& operator=(const Mp4FileSink&) = delete;

    uint64_t Pos() const { return flushed_ + buf_.size(); }

    void Write(const uint8_t* p, size_t n) {
        if (!ok_) return;
        if (buf_.size() + n > kBufferBytes) {
            Flush();
            if (n >= kBufferBytes) {
                WriteRaw(p, n);
                flushed_ += n;
                return;
            }
        }
        buf_.insert(buf_.end(), p, p + n);
    }
    void Write(const std::vector<uint8_t>& v) { Write(v.data(), v.size()); }

    // Overwrites bytes already written (a box size), then appending continues at the end.
    void Patch(uint64_t pos, const uint8_t* p, size_t n) {
        Flush();
        if (!ok_) return;
        ok_ = SeekTo(pos);
        if (ok_) WriteRaw(p, n);
        if (ok_) ok_ = SeekTo(flushed_);
    }

    // The file is deleted on destruction instead of kept.
    void Discard() { ok_ = false; keep_ = false; }
    // A failed write keeps the file instead of deleting it (a recording's footage).
    void KeepOnFailure() { keep_ = true; }
    // Closes the file as it stands, as a crash would leave it (tests).
    void Abandon() {
        Flush();
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }

    bool Finish() {
        Flush();
        return ok_;
    }

private:
    static constexpr size_t kBufferBytes = 4u << 20;

    void Flush() {
        if (!ok_ || buf_.empty()) return;
        WriteRaw(buf_.data(), buf_.size());
        flushed_ += buf_.size();
        buf_.clear();
    }
    void WriteRaw(const uint8_t* p, size_t n) {
        while (ok_ && n > 0) {
            const DWORD chunk = static_cast<DWORD>((std::min)(n, size_t{1} << 30));
            DWORD       wrote = 0;
            if (!WriteFile(handle_, p, chunk, &wrote, nullptr) || wrote == 0) {
                ok_ = false;
                return;
            }
            p += wrote;
            n -= wrote;
        }
    }
    bool SeekTo(uint64_t pos) {
        LARGE_INTEGER li;
        li.QuadPart = static_cast<LONGLONG>(pos);
        return SetFilePointerEx(handle_, li, nullptr, FILE_BEGIN) != 0;
    }

    std::wstring         path_;
    HANDLE               handle_ = INVALID_HANDLE_VALUE;
    bool                 ok_ = false;
    bool                 keep_ = false;
    std::vector<uint8_t> buf_;
    uint64_t             flushed_ = 0;  // bytes already handed to WriteFile
};

// The video sample entry for `codec`; its config is empty when the codec header didn't parse.
VideoEntry MakeVideoEntry(const std::vector<uint8_t>& codec_header, VideoCodec codec, uint32_t width,
                          uint32_t height, MuxPicture picture) {
    VideoEntry entry = codec == VideoCodec::AV1  ? VideoEntry{"av01", "av1C", BuildAv1C(codec_header.data(), codec_header.size())}
                     : codec == VideoCodec::HEVC ? VideoEntry{"hvc1", "hvcC", BuildHvcC(codec_header)}
                                                 : VideoEntry{"avc1", "avcC", BuildAvcC(codec_header)};
    entry.picture.width = picture.width ? (std::min)(picture.width, width) : width;
    entry.picture.height = picture.height ? (std::min)(picture.height, height) : height;
    return entry;
}

// One video sample into the mdat. H.264 and HEVC: ConvertAnnexBSample's conversion (parameter sets
// and HEVC's AUD dropped: the sample entry carries them), written straight to the sink with no
// per-sample copy. AV1: the temporal unit minus the OBUs MP4 keeps out of samples, through
// `scratch`. False: a malformed AV1 temporal unit.
bool WriteVideoSampleTo(Mp4FileSink& sink, VideoCodec codec, const std::vector<uint8_t>& annexb,
                        std::vector<uint8_t>& scratch, uint32_t& sample_size) {
    sample_size = 0;
    if (codec == VideoCodec::AV1) {
        scratch.clear();
        if (!FilterAv1Sample(annexb.data(), annexb.size(), scratch)) return false;
        sink.Write(scratch);
        sample_size = static_cast<uint32_t>(scratch.size());
        return true;
    }
    const bool hevc = codec == VideoCodec::HEVC;
    for (const auto& n : SplitAnnexB(annexb.data(), annexb.size())) {
        if (n.length == 0) continue;
        if (hevc) {
            const uint8_t type = HevcNalType(annexb.data(), n);
            if (type >= kHevcVps && type <= kHevcAud) continue;  // VPS / SPS / PPS / AUD
        } else {
            const uint8_t type = NalType(annexb.data(), n);
            if (type == 7 || type == 8) continue;  // SPS / PPS: avcC carries them
        }
        const uint8_t len_be[4] = {uint8_t(n.length >> 24), uint8_t(n.length >> 16),
                                   uint8_t(n.length >> 8), uint8_t(n.length)};
        sink.Write(len_be, 4);
        sink.Write(annexb.data() + n.offset, n.length);
        sample_size += static_cast<uint32_t>(4 + n.length);
    }
    return true;
}

// The 8-byte free box, then the mdat header (size patched by PatchMdatSize). Returns free's offset.
uint64_t WriteMdatHeader(Mp4FileSink& sink) {
    const uint64_t free_start = sink.Pos();
    ByteWriter hdr;
    WriteBox(hdr, 8, "free");
    WriteBox(hdr, 0, "mdat");
    sink.Write(hdr.Data());
    return free_start;
}

// Patches the mdat's size once its end is known: 32-bit when it fits, else free + mdat become one
// 64-bit mdat header in the same 16 bytes (ffmpeg's trick).
void PatchMdatSize(Mp4FileSink& sink, uint64_t free_start, uint64_t mdat_end) {
    const uint64_t mdat_start = free_start + 8;
    if (mdat_end - mdat_start <= UINT32_MAX) {
        const uint32_t size = static_cast<uint32_t>(mdat_end - mdat_start);
        const uint8_t  be[4] = {uint8_t(size >> 24), uint8_t(size >> 16), uint8_t(size >> 8), uint8_t(size)};
        sink.Patch(mdat_start, be, 4);
    } else {
        ByteWriter wide;  // size = 1, then the 64-bit largesize, starting where free was
        wide.WB32(1);
        wide.WriteBytes("mdat", 4);
        wide.WB64(mdat_end - free_start);
        sink.Patch(free_start, wide.Data().data(), wide.Data().size());
    }
}

// MP4 timestamps are seconds since 1904-01-01; 2082844800 is the offset to the Unix epoch.
uint64_t Mp4Now() { return static_cast<uint64_t>(std::time(nullptr)) + 2082844800ULL; }

// Appends one stts duration, run-length compressed.
void AddDelta(TrackTiming& t, uint32_t delta) {
    if (!t.deltas.empty() && t.deltas.back().delta == delta) t.deltas.back().count++;
    else t.deltas.push_back({1, delta});
}

}  // namespace

bool MuxWriteMp4(const std::wstring& path, const std::vector<uint8_t>& codec_header,
                  uint32_t width, uint32_t height, uint32_t fps,
                  const std::vector<MuxVideoSample>& aus, const MuxReadSample& read,
                  const std::vector<MuxAudioTrack>& audio_tracks, VideoCodec codec,
                  uint32_t last_sample_ticks, MuxPicture picture, const std::vector<MuxChapter>* chapters) {
    if (aus.empty() || !aus.front().is_keyframe)
        die("mux: MuxWriteMp4 called with no AUs, or a range not starting on a keyframe");

    VideoEntry entry = MakeVideoEntry(codec_header, codec, width, height, picture);
    if (entry.config.empty()) {
        Log::Error("mux: %s codec header did not parse (%zu bytes)", VideoCodecName(codec), codec_header.size());
        return false;
    }
    // WriteDescLen's single-byte lengths: esds wraps the ASC in ~23 bytes of fixed descriptors.
    for (const auto& track : audio_tracks) {
        if (track.asc.size() > 100) {
            Log::Error("mux: AudioSpecificConfig of %zu bytes doesn't fit esds' 1-byte lengths", track.asc.size());
            return false;
        }
    }

    Mp4FileSink sink(path);
    {
        ByteWriter ftyp;
        WriteFtyp(ftyp, codec);
        sink.Write(ftyp.Data());
    }

    // mdat, written before moov so sample offsets are known by construction: box header now (size
    // patched after), then every sample's data back to back in one chunk — video first, then audio
    // (if present). An 8-byte free box goes first (ffmpeg's trick): if the mdat passes 4 GB, the
    // free box and the 32-bit header become one 64-bit mdat header in the same 16 bytes.
    const uint64_t free_start = WriteMdatHeader(sink);
    const uint64_t mdat_data_start = sink.Pos();

    TrackTiming t;
    t.timescale         = fps;
    t.mdat_data_offset  = mdat_data_start;
    t.sample_sizes.reserve(aus.size());
    t.sync_samples.reserve(aus.size() / 8 + 1);

    std::vector<uint8_t> annexb, obus;
    for (size_t i = 0; i < aus.size(); ++i) {
        if (!read(i, annexb)) {
            sink.Discard();
            return false;
        }
        uint32_t sample_size = 0;
        if (!WriteVideoSampleTo(sink, codec, annexb, obus, sample_size)) {
            Log::Error("mux: malformed AV1 OBU in sample %zu", i);
            sink.Discard();
            return false;
        }
        t.sample_sizes.push_back(sample_size);
        if (aus[i].is_keyframe) t.sync_samples.push_back(static_cast<uint32_t>(i + 1));  // 1-indexed
    }

    // stts: per-sample duration in timescale units, run-length compressed. timescale == fps, so
    // one CFR tick's worth of duration is exactly one timescale unit — a tick_index delta of 1
    // (the normal case) is a duration of 1, with no float rounding anywhere in this computation.
    uint64_t total_ticks = 0;
    for (size_t i = 0; i + 1 < aus.size(); ++i) {
        const uint64_t delta = aus[i + 1].tick_index - aus[i].tick_index;
        total_ticks += delta;
        if (!t.deltas.empty() && t.deltas.back().delta == delta) {
            t.deltas.back().count++;
        } else {
            t.deltas.push_back({1, static_cast<uint32_t>(delta)});
        }
    }
    // Last sample has no following AU to diff against; the caller says how long it held (one tick
    // unless a trim cut before a gap), so stts entry counts equal the sample count (ISO/IEC 14496-12
    // §8.6.1.2 requires this).
    {
        const uint32_t last_delta = last_sample_ticks ? last_sample_ticks : 1;
        total_ticks += last_delta;
        if (!t.deltas.empty() && t.deltas.back().delta == last_delta) t.deltas.back().count++;
        else t.deltas.push_back({1, last_delta});
    }
    t.duration = total_ticks;

    // N audio tracks, each written back to back
    // into the same mdat the video samples just filled. Every AAC frame is a fixed
    // kSamplesPerFrame-sample duration — unlike video's variable-tick-delta stts, each track's stts
    // is always a single-entry run (one delta, repeated for every sample), since MF's AAC encoder
    // never emits a partial-duration frame. `audio_track_timings` must outlive WriteMoov below —
    // AudioMoovParams::timing points into it, so it's declared before that call and not touched
    // again after.
    constexpr uint32_t kSamplesPerAacFrame = 1024;  // AacEncoder::kSamplesPerFrame
    std::vector<TrackTiming> audio_track_timings(audio_tracks.size());
    for (size_t i = 0; i < audio_tracks.size(); ++i) {
        const auto& track = audio_tracks[i];
        TrackTiming& audio_t = audio_track_timings[i];
        audio_t.timescale        = track.sample_rate;
        audio_t.mdat_data_offset = sink.Pos();
        audio_t.sample_sizes.reserve(track.frames.size());
        for (const auto& frame : track.frames) {
            sink.Write(frame.data);
            audio_t.sample_sizes.push_back(static_cast<uint32_t>(frame.data.size()));
        }
        audio_t.deltas.push_back({static_cast<uint32_t>(track.frames.size()), kSamplesPerAacFrame});
        audio_t.duration = static_cast<uint64_t>(track.frames.size()) * kSamplesPerAacFrame;
    }

    PatchMdatSize(sink, free_start, sink.Pos());
    const uint64_t creation_time = Mp4Now();

    std::vector<AudioMoovParams> audio_moov_params(audio_tracks.size());
    for (size_t i = 0; i < audio_tracks.size(); ++i) {
        const auto& track = audio_tracks[i];
        AudioMoovParams& p = audio_moov_params[i];
        p.sample_rate = track.sample_rate;
        p.asc         = &track.asc;
        p.bitrate_bps = track.bitrate_bps;  // esds's maxBitrate/avgBitrate — informative metadata
                                              // only, not used to decode
        p.timing      = &audio_track_timings[i];
        p.name        = track.name;
        p.lang_packed = PackIso639Lang(track.language);
        p.skip_samples = track.skip_samples;
    }
    ByteWriter moov;
    WriteMoov(moov, creation_time, width, height, entry, t, audio_moov_params, chapters);
    sink.Write(moov.Data());
    return sink.Finish();
}

// --- Mp4StreamWriter ------------------------------------------------------------------------------
//
// The journal (Open's `journal_path`): what the moov will need, appended as the file is written, so
// a recording cut off by a crash or power loss can still be finished (Recover). Little-endian:
//   header   "OMBRJ001", the mp4 path (u32 wchar count + UTF-16), free_start u64, codec u8, width,
//            height, fps, picture width, picture height (u32 each), codec header (u32 + bytes),
//            audio track count u32, then per track: name, language (u32 + bytes each), sample rate,
//            bitrate (u32), ASC (u32 + bytes), skip_samples u32
//   records  'V' offset u64, size u32, keyframe u8, tick u64     one video sample
//            'A' track u8, offset u64, size u32                  one AAC frame
//            'M' seconds f64, title (u32 + bytes)                 a bookmark (a chapter)
// The header is on disk before the first sample; records reach it at every Flush, after the samples
// they describe, so the journal never names bytes the file doesn't have. A torn last record is
// ignored.

namespace {

constexpr char kJournalMagic[8] = {'O', 'M', 'B', 'R', 'J', '0', '0', '1'};

void JPut(std::vector<uint8_t>& j, const void* p, size_t n) {
    j.insert(j.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
}
template <class T> void JPutT(std::vector<uint8_t>& j, T v) { JPut(j, &v, sizeof(v)); }
void JPutBlob(std::vector<uint8_t>& j, const void* p, size_t n) {
    JPutT<uint32_t>(j, static_cast<uint32_t>(n));
    JPut(j, p, n);
}

class JReader {
public:
    explicit JReader(const std::vector<uint8_t>& d) : d_(d) {}
    bool   Ok() const { return ok_; }
    size_t Left() const { return d_.size() - pos_; }
    template <class T> T Get() {
        T v{};
        if (pos_ + sizeof(T) > d_.size()) { ok_ = false; return v; }
        std::memcpy(&v, d_.data() + pos_, sizeof(T));
        pos_ += sizeof(T);
        return v;
    }
    std::vector<uint8_t> Blob() {
        const uint32_t n = Get<uint32_t>();
        if (!ok_ || pos_ + n > d_.size()) { ok_ = false; return {}; }
        std::vector<uint8_t> out(d_.begin() + pos_, d_.begin() + pos_ + n);
        pos_ += n;
        return out;
    }

private:
    const std::vector<uint8_t>& d_;
    size_t                      pos_ = 0;
    bool                        ok_ = true;
};

bool WriteAllTo(HANDLE h, const std::vector<uint8_t>& data) {
    const uint8_t* p = data.data();
    size_t n = data.size();
    while (n > 0) {
        DWORD wrote = 0;
        if (!WriteFile(h, p, static_cast<DWORD>((std::min)(n, size_t{1} << 30)), &wrote, nullptr) || wrote == 0) return false;
        p += wrote;
        n -= wrote;
    }
    return true;
}

bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart < (1ll << 31);
    if (ok) {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = out.empty() || (ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size());
    }
    CloseHandle(h);
    return ok;
}

}  // namespace

struct Mp4StreamWriter::Impl {
    explicit Impl(const std::wstring& path) : sink(path) {}
    Impl(const std::wstring& path, uint64_t resume_at) : sink(path, resume_at) {}
    ~Impl() { CloseJournal(); }

    Mp4FileSink                  sink;
    VideoCodec                   codec = VideoCodec::H264;
    VideoEntry                   entry;
    uint32_t                     width = 0, height = 0;
    uint64_t                     free_start = 0;
    TrackTiming                  video;
    bool                         have_video = false;
    uint64_t                     last_tick = 0;
    std::vector<AudioTrackSpec>  audio_specs;
    std::vector<TrackTiming>     audio;
    // The track the last sample went to (an audio index, kVideo, or kNone before the first): a
    // sample for another track starts a new chunk.
    static constexpr size_t      kNone  = static_cast<size_t>(-2);
    static constexpr size_t      kVideo = static_cast<size_t>(-1);
    size_t                       current = kNone;
    std::vector<uint8_t>         scratch;
    bool                         failed = false;
    bool                         finished = false;

    std::vector<MuxChapter>      chapters;  // AddMarker, in time order
    std::wstring                 journal_path;
    HANDLE                       journal = INVALID_HANDLE_VALUE;
    std::vector<uint8_t>         journal_buf;  // records not yet written (Flush writes them)

    void CloseJournal() {
        if (journal != INVALID_HANDLE_VALUE) CloseHandle(journal);
        journal = INVALID_HANDLE_VALUE;
    }
    void DeleteJournal() {
        CloseJournal();
        if (!journal_path.empty()) DeleteFileW(journal_path.c_str());
    }

    void StartChunkIfNeeded(size_t track, TrackTiming& t, uint64_t offset) {
        if (current == track && !t.chunk_offsets.empty()) {
            ++t.chunk_samples.back();
            return;
        }
        current = track;
        t.chunk_offsets.push_back(offset);
        t.chunk_samples.push_back(1);
    }

    // The sample tables' side of a sample, shared by the live writer and Recover.
    void AccountVideo(uint64_t offset, uint32_t size, bool is_keyframe, uint64_t tick_index) {
        if (have_video) {
            // The previous sample held until this one. Never 0: a non-increasing tick is one frame.
            const uint64_t delta = tick_index > last_tick ? tick_index - last_tick : 1;
            AddDelta(video, static_cast<uint32_t>((std::min)(delta, uint64_t{UINT32_MAX})));
            video.duration += delta;
        }
        StartChunkIfNeeded(kVideo, video, offset);
        video.sample_sizes.push_back(size);
        video.total_sample_bytes += size;
        if (is_keyframe) video.sync_samples.push_back(static_cast<uint32_t>(video.sample_sizes.size()));
        have_video = true;
        last_tick  = tick_index;
    }
    void AccountAudio(size_t track, uint64_t offset, uint32_t size) {
        TrackTiming& t = audio[track];
        StartChunkIfNeeded(track, t, offset);
        t.sample_sizes.push_back(size);
        t.total_sample_bytes += size;
        constexpr uint32_t kSamplesPerAacFrame = 1024;  // AacEncoder::kSamplesPerFrame
        AddDelta(t, kSamplesPerAacFrame);
        t.duration += kSamplesPerAacFrame;
    }

    // mdat size and moov, appended at the sink's position.
    bool WriteEnd() {
        // The last sample has no next one to measure against: one tick.
        AddDelta(video, 1);
        video.duration += 1;
        // Chunk offsets are absolute, so mdat_data_offset (the single-chunk field) isn't read.
        PatchMdatSize(sink, free_start, sink.Pos());
        std::vector<AudioMoovParams> params;
        for (size_t i = 0; i < audio.size(); ++i) {
            if (audio[i].sample_sizes.empty()) continue;  // stco/stsc need at least one chunk
            const AudioTrackSpec& spec = audio_specs[i];
            AudioMoovParams p;
            p.sample_rate  = spec.sample_rate;
            p.asc          = &spec.asc;
            p.bitrate_bps  = spec.bitrate_bps;
            p.timing       = &audio[i];
            p.name         = spec.name;
            p.lang_packed  = PackIso639Lang(spec.language);
            p.skip_samples = spec.skip_samples;
            params.push_back(std::move(p));
        }
        ByteWriter moov;
        WriteMoov(moov, Mp4Now(), width, height, entry, video, params, &chapters);
        sink.Write(moov.Data());
        finished = true;
        const bool ok = sink.Finish();
        sink.Abandon();  // closed now: the Clips screen and players can open it while the writer lives
        return ok;
    }
};

Mp4StreamWriter::Mp4StreamWriter() = default;

Mp4StreamWriter::~Mp4StreamWriter() {
    if (impl_ && !impl_->finished) {
        impl_->sink.Discard();  // never finished: delete, as a failed clip
        impl_->DeleteJournal();
    }
}

bool Mp4StreamWriter::Open(const std::wstring& path, const std::vector<uint8_t>& codec_header, uint32_t width,
                           uint32_t height, uint32_t fps, VideoCodec codec, MuxPicture picture,
                           const std::vector<AudioTrackSpec>& audio_tracks, const std::wstring& journal_path) {
    impl_ = std::make_unique<Impl>(path);
    Impl& m = *impl_;
    m.codec  = codec;
    m.entry  = MakeVideoEntry(codec_header, codec, width, height, picture);
    m.width  = width;
    m.height = height;
    if (m.entry.config.empty()) {
        Log::Error("recording: %s codec header did not parse (%zu bytes)", VideoCodecName(codec), codec_header.size());
        m.failed = true;
        return false;
    }
    for (const auto& track : audio_tracks) {
        if (track.asc.size() > 100) {
            Log::Error("recording: AudioSpecificConfig of %zu bytes doesn't fit esds' 1-byte lengths", track.asc.size());
            m.failed = true;
            return false;
        }
    }
    m.video.timescale = fps;
    m.audio_specs     = audio_tracks;
    m.audio.resize(audio_tracks.size());
    for (size_t i = 0; i < audio_tracks.size(); ++i) m.audio[i].timescale = audio_tracks[i].sample_rate;

    ByteWriter ftyp;
    WriteFtyp(ftyp, codec);
    m.sink.Write(ftyp.Data());
    m.free_start = WriteMdatHeader(m.sink);
    m.video.mdat_data_offset = m.sink.Pos();
    if (!m.sink.Finish()) {  // flushes: a folder that can't take the file says so now
        m.failed = true;
        return false;
    }

    if (!journal_path.empty()) {
        std::vector<uint8_t> h;
        JPut(h, kJournalMagic, sizeof(kJournalMagic));
        JPutBlob(h, path.data(), path.size() * sizeof(wchar_t));
        JPutT<uint64_t>(h, m.free_start);
        JPutT<uint8_t>(h, static_cast<uint8_t>(codec));
        for (uint32_t v : {width, height, fps, picture.width, picture.height}) JPutT<uint32_t>(h, v);
        JPutBlob(h, codec_header.data(), codec_header.size());
        JPutT<uint32_t>(h, static_cast<uint32_t>(audio_tracks.size()));
        for (const auto& t : audio_tracks) {
            JPutBlob(h, t.name.data(), t.name.size());
            JPutBlob(h, t.language.data(), t.language.size());
            JPutT<uint32_t>(h, t.sample_rate);
            JPutT<uint32_t>(h, t.bitrate_bps);
            JPutBlob(h, t.asc.data(), t.asc.size());
            JPutT<uint32_t>(h, t.skip_samples);
        }
        EnsureParentDir(journal_path);
        m.journal_path = journal_path;
        m.journal = CreateFileW(journal_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
        // Recording goes on without one: only crash recovery is lost.
        if (m.journal == INVALID_HANDLE_VALUE || !WriteAllTo(m.journal, h) || !FlushFileBuffers(m.journal)) {
            Log::Warn("recording: couldn't write the journal \"%ls\" (err=%lu); a crash would lose this file",
                      journal_path.c_str(), GetLastError());
            m.DeleteJournal();
            m.journal_path.clear();
        }
    }
    return true;
}

bool Mp4StreamWriter::WriteVideo(const std::vector<uint8_t>& au, bool is_keyframe, uint64_t tick_index) {
    if (!impl_ || impl_->failed || impl_->finished) return false;
    Impl& m = *impl_;
    if (!m.have_video && !is_keyframe) return true;  // a stream starts at a keyframe; skip to one
    const uint64_t offset = m.sink.Pos();
    uint32_t size = 0;
    if (!WriteVideoSampleTo(m.sink, m.codec, au, m.scratch, size)) {
        Log::Error("recording: malformed AV1 OBU in sample %zu", m.video.sample_sizes.size());
        m.failed = true;
        return false;
    }
    m.AccountVideo(offset, size, is_keyframe, tick_index);
    if (m.journal != INVALID_HANDLE_VALUE) {
        JPutT<uint8_t>(m.journal_buf, 'V');
        JPutT<uint64_t>(m.journal_buf, offset);
        JPutT<uint32_t>(m.journal_buf, size);
        JPutT<uint8_t>(m.journal_buf, is_keyframe ? 1 : 0);
        JPutT<uint64_t>(m.journal_buf, tick_index);
    }
    return true;
}

bool Mp4StreamWriter::WriteAudio(size_t track, const std::vector<uint8_t>& frame) {
    if (!impl_ || impl_->failed || impl_->finished || track >= impl_->audio.size()) return false;
    Impl& m = *impl_;
    const uint64_t offset = m.sink.Pos();
    m.sink.Write(frame);
    m.AccountAudio(track, offset, static_cast<uint32_t>(frame.size()));
    if (m.journal != INVALID_HANDLE_VALUE) {
        JPutT<uint8_t>(m.journal_buf, 'A');
        JPutT<uint8_t>(m.journal_buf, static_cast<uint8_t>(track));
        JPutT<uint64_t>(m.journal_buf, offset);
        JPutT<uint32_t>(m.journal_buf, static_cast<uint32_t>(frame.size()));
    }
    return true;
}

void Mp4StreamWriter::AddMarker(double seconds, const std::string& title) {
    if (!impl_ || impl_->finished) return;
    Impl& m = *impl_;
    const auto at = std::upper_bound(m.chapters.begin(), m.chapters.end(), seconds,
                                     [](double s, const MuxChapter& c) { return s < c.seconds; });
    m.chapters.insert(at, MuxChapter{seconds, title});
    if (m.journal != INVALID_HANDLE_VALUE) {
        JPutT<uint8_t>(m.journal_buf, 'M');
        JPutT<double>(m.journal_buf, seconds);
        JPutBlob(m.journal_buf, title.data(), title.size());
    }
}

bool Mp4StreamWriter::Flush() {
    if (!impl_ || impl_->failed) return false;
    Impl& m = *impl_;
    if (!m.sink.Finish()) m.failed = true;
    // After the samples: the journal never names bytes the file doesn't have yet.
    if (!m.failed && m.journal != INVALID_HANDLE_VALUE && !m.journal_buf.empty()) {
        if (!WriteAllTo(m.journal, m.journal_buf)) {
            Log::Warn("recording: the journal stopped taking writes (err=%lu); a crash would lose this file",
                      GetLastError());
            m.DeleteJournal();
            m.journal_path.clear();
        }
        m.journal_buf.clear();
    }
    return !m.failed;
}

uint64_t Mp4StreamWriter::Bytes() const { return impl_ ? impl_->sink.Pos() : 0; }

double Mp4StreamWriter::VideoSeconds() const {
    if (!impl_ || !impl_->have_video || !impl_->video.timescale) return 0;
    // Until Finish, the newest sample's own tick isn't counted yet.
    return static_cast<double>(impl_->video.duration + (impl_->finished ? 0 : 1)) / impl_->video.timescale;
}

size_t Mp4StreamWriter::VideoSamples() const { return impl_ ? impl_->video.sample_sizes.size() : 0; }

bool Mp4StreamWriter::Finish() {
    if (!impl_ || impl_->finished) return false;
    Impl& m = *impl_;
    if (m.failed || !m.have_video) {
        // Nothing playable: no video, or a write failed (a full disk can't take the moov either).
        // A failed write keeps what reached the disk, and its journal for a Recover later; an empty
        // file goes.
        if (!m.have_video) {
            m.sink.Discard();
            m.DeleteJournal();
        } else {
            m.sink.KeepOnFailure();
            Flush();
            m.CloseJournal();
        }
        m.finished = true;
        return false;
    }
    m.sink.KeepOnFailure();  // a moov that fails to write still leaves the footage for Recover
    const bool ok = m.WriteEnd();
    if (ok) m.DeleteJournal();
    else m.CloseJournal();  // kept: the next start tries again
    return ok;
}

void Mp4StreamWriter::AbandonForTest() {
    if (!impl_) return;
    Flush();
    impl_->sink.KeepOnFailure();
    impl_->sink.Abandon();
    impl_->CloseJournal();
    impl_->finished = true;
}

bool Mp4StreamWriter::Recover(const std::wstring& journal_path, RecoveredStream* out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    std::vector<uint8_t> j;
    if (!ReadWholeFile(journal_path, j)) return fail("can't read the journal");
    JReader r(j);
    char magic[8] = {};
    for (char& c : magic) c = static_cast<char>(r.Get<uint8_t>());
    if (!r.Ok() || std::memcmp(magic, kJournalMagic, sizeof(magic)) != 0) return fail("not a recording journal");
    const std::vector<uint8_t> path_bytes = r.Blob();
    std::wstring path(path_bytes.size() / sizeof(wchar_t), L'\0');
    if (!path.empty()) std::memcpy(path.data(), path_bytes.data(), path.size() * sizeof(wchar_t));
    const uint64_t free_start = r.Get<uint64_t>();
    const auto     codec      = static_cast<VideoCodec>(r.Get<uint8_t>());
    const uint32_t width = r.Get<uint32_t>(), height = r.Get<uint32_t>(), fps = r.Get<uint32_t>();
    const uint32_t pic_w = r.Get<uint32_t>(), pic_h = r.Get<uint32_t>();
    const std::vector<uint8_t> codec_header = r.Blob();
    const uint32_t tracks = r.Get<uint32_t>();
    std::vector<AudioTrackSpec> specs;
    for (uint32_t i = 0; i < tracks && r.Ok() && i < 64; ++i) {
        AudioTrackSpec s;
        const auto name = r.Blob(), lang = r.Blob();
        s.name.assign(name.begin(), name.end());
        s.language.assign(lang.begin(), lang.end());
        s.sample_rate  = r.Get<uint32_t>();
        s.bitrate_bps  = r.Get<uint32_t>();
        s.asc          = r.Blob();
        s.skip_samples = r.Get<uint32_t>();
        specs.push_back(std::move(s));
    }
    if (!r.Ok() || path.empty() || !fps || specs.size() != tracks) return fail("the journal's header is damaged");
    if (out) out->path = path;

    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return fail("the recording's file is gone");
    const uint64_t file_size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;

    // Replay the records against the tables; stop at the first one the file doesn't hold.
    Impl tables(L"");  // no sink yet: Mp4FileSink("") opens nothing
    tables.codec = codec;
    tables.audio_specs = specs;
    tables.audio.resize(specs.size());
    for (size_t i = 0; i < specs.size(); ++i) tables.audio[i].timescale = specs[i].sample_rate;
    tables.video.timescale = fps;
    uint64_t data_end = 0, samples = 0;
    while (r.Left() > 0) {
        const uint8_t kind = r.Get<uint8_t>();
        if (kind == 'V') {
            const uint64_t off = r.Get<uint64_t>();
            const uint32_t size = r.Get<uint32_t>();
            const bool     key = r.Get<uint8_t>() != 0;
            const uint64_t tick = r.Get<uint64_t>();
            if (!r.Ok() || off + size > file_size) break;
            tables.AccountVideo(off, size, key, tick);
            data_end = (std::max)(data_end, off + size);
        } else if (kind == 'M') {
            const double seconds = r.Get<double>();
            const std::vector<uint8_t> title = r.Blob();
            if (!r.Ok()) break;
            tables.chapters.push_back({seconds, std::string(title.begin(), title.end())});
            continue;  // not a sample
        } else if (kind == 'A') {
            const uint8_t  track = r.Get<uint8_t>();
            const uint64_t off = r.Get<uint64_t>();
            const uint32_t size = r.Get<uint32_t>();
            if (!r.Ok() || off + size > file_size || track >= specs.size()) break;
            tables.AccountAudio(track, off, size);
            data_end = (std::max)(data_end, off + size);
        } else {
            break;
        }
        ++samples;
    }
    if (!tables.have_video) return fail("no video reached the disk");

    // The file from its last whole sample on: truncated there, then the mdat size and the moov.
    Impl m(path, data_end);
    m.codec       = codec;
    m.entry       = MakeVideoEntry(codec_header, codec, width, height, {pic_w, pic_h});
    m.width       = width;
    m.height      = height;
    m.free_start  = free_start;
    m.video       = std::move(tables.video);
    m.have_video  = true;
    m.audio_specs = std::move(specs);
    m.audio       = std::move(tables.audio);
    m.chapters    = std::move(tables.chapters);
    std::stable_sort(m.chapters.begin(), m.chapters.end(),
                     [](const MuxChapter& a, const MuxChapter& b) { return a.seconds < b.seconds; });
    if (m.entry.config.empty()) return fail("the journal's codec header doesn't parse");
    m.sink.KeepOnFailure();
    if (!m.WriteEnd()) return fail("couldn't write the recovered file's index (disk full?)");
    if (out) {
        out->seconds = static_cast<double>(m.video.duration) / fps;
        out->samples = samples;
    }
    return true;
}

bool MuxWriteMp4(const std::wstring& path, const std::vector<uint8_t>& codec_header,
                  uint32_t width, uint32_t height, uint32_t fps, const std::vector<MuxAu>& aus,
                  const std::vector<MuxAudioTrack>& audio_tracks, VideoCodec codec, MuxPicture picture) {
    std::vector<MuxVideoSample> samples;
    samples.reserve(aus.size());
    for (const MuxAu& au : aus) samples.push_back({au.is_keyframe, au.tick_index});
    return MuxWriteMp4(path, codec_header, width, height, fps, samples,
                       [&](size_t i, std::vector<uint8_t>& out) { out = aus[i].annexb; return true; },
                       audio_tracks, codec, 1, picture);
}

}  // namespace ombra
