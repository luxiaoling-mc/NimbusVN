#include "emote/bc7decomp.h"

#include <cstring>
#include <utility>

namespace nimbus::emote {
namespace {

// Standard BC7/BPTC interpolation weights (0..64).
constexpr uint8_t kWeights2[4] = {0, 21, 43, 64};
constexpr uint8_t kWeights3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
constexpr uint8_t kWeights4[16] = {0, 4, 9, 13, 17, 21, 26, 30,
                                   34, 38, 43, 47, 51, 55, 60, 64};

// 2-subset partition table (64 patterns, 16 texels each, values 0/1).
constexpr uint8_t kPartition2[64 * 16] = {
    0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1,
    0, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1,
    0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 1, 1,
    0, 0, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 1, 0, 0, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 0, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1,
    0, 0, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 1,
    0, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1,
    0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 1, 0, 1, 1, 1, 1,
    0, 1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 1, 0,
    0, 1, 1, 1, 0, 0, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0,
    0, 0, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 1, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 0, 0,
    0, 1, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 1,
    0, 0, 1, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0,
    0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 1, 0, 0,
    0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0,
    0, 0, 1, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 1, 0, 0,
    0, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 0, 1, 0, 0, 0,
    0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0,
    0, 1, 1, 1, 0, 0, 0, 1, 1, 0, 0, 0, 1, 1, 1, 0,
    0, 0, 1, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 1, 0, 0,
    0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1,
    0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1,
    0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0,
    0, 0, 1, 1, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 0, 0,
    0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0,
    0, 1, 0, 1, 0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1,
    0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 1,
    0, 1, 1, 1, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 1, 0,
    0, 0, 0, 1, 0, 0, 1, 1, 1, 1, 0, 0, 1, 0, 0, 0,
    0, 0, 1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 0, 0,
    0, 0, 1, 1, 1, 0, 1, 1, 1, 1, 0, 1, 1, 1, 0, 0,
    0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0,
    0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1,
    0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1,
    0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0,
    0, 1, 0, 0, 1, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0,
    0, 0, 1, 0, 0, 1, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 0, 0, 1, 0,
    0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 0, 0, 1, 0, 0,
    0, 1, 1, 0, 1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1,
    0, 0, 1, 1, 0, 1, 1, 0, 1, 1, 0, 0, 1, 0, 0, 1,
    0, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 1, 1, 1, 0, 0,
    0, 0, 1, 1, 1, 0, 0, 1, 1, 1, 0, 0, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 0, 0, 1,
    0, 1, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 1, 0, 0, 1,
    0, 1, 1, 1, 1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 1,
    0, 0, 0, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 1, 1, 1,
    0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1,
    0, 0, 1, 1, 0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0,
    0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0,
    0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 1, 1, 0, 1, 1, 1,
};

// 3-subset partition table (64 patterns, 16 texels each, values 0/1/2).
constexpr uint8_t kPartition3[64 * 16] = {
    0, 0, 1, 1, 0, 0, 1, 1, 0, 2, 2, 1, 2, 2, 2, 2,
    0, 0, 0, 1, 0, 0, 1, 1, 2, 2, 1, 1, 2, 2, 2, 1,
    0, 0, 0, 0, 2, 0, 0, 1, 2, 2, 1, 1, 2, 2, 1, 1,
    0, 2, 2, 2, 0, 0, 2, 2, 0, 0, 1, 1, 0, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 1, 1, 2, 2,
    0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 2, 2, 0, 0, 2, 2,
    0, 0, 2, 2, 0, 0, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 1, 1, 2, 2, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2,
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2,
    0, 0, 1, 2, 0, 0, 1, 2, 0, 0, 1, 2, 0, 0, 1, 2,
    0, 1, 1, 2, 0, 1, 1, 2, 0, 1, 1, 2, 0, 1, 1, 2,
    0, 1, 2, 2, 0, 1, 2, 2, 0, 1, 2, 2, 0, 1, 2, 2,
    0, 0, 1, 1, 0, 1, 1, 2, 1, 1, 2, 2, 1, 2, 2, 2,
    0, 0, 1, 1, 2, 0, 0, 1, 2, 2, 0, 0, 2, 2, 2, 0,
    0, 0, 0, 1, 0, 0, 1, 1, 0, 1, 1, 2, 1, 1, 2, 2,
    0, 1, 1, 1, 0, 0, 1, 1, 2, 0, 0, 1, 2, 2, 0, 0,
    0, 0, 0, 0, 1, 1, 2, 2, 1, 1, 2, 2, 1, 1, 2, 2,
    0, 0, 2, 2, 0, 0, 2, 2, 0, 0, 2, 2, 1, 1, 1, 1,
    0, 1, 1, 1, 0, 1, 1, 1, 0, 2, 2, 2, 0, 2, 2, 2,
    0, 0, 0, 1, 0, 0, 0, 1, 2, 2, 2, 1, 2, 2, 2, 1,
    0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 2, 2, 0, 1, 2, 2,
    0, 0, 0, 0, 1, 1, 0, 0, 2, 2, 1, 0, 2, 2, 1, 0,
    0, 1, 2, 2, 0, 1, 2, 2, 0, 0, 1, 1, 0, 0, 0, 0,
    0, 0, 1, 2, 0, 0, 1, 2, 1, 1, 2, 2, 2, 2, 2, 2,
    0, 1, 1, 0, 1, 2, 2, 1, 1, 2, 2, 1, 0, 1, 1, 0,
    0, 0, 0, 0, 0, 1, 1, 0, 1, 2, 2, 1, 1, 2, 2, 1,
    0, 0, 2, 2, 1, 1, 0, 2, 1, 1, 0, 2, 0, 0, 2, 2,
    0, 1, 1, 0, 0, 1, 1, 0, 2, 0, 0, 2, 2, 2, 2, 2,
    0, 0, 1, 1, 0, 1, 2, 2, 0, 1, 2, 2, 0, 0, 1, 1,
    0, 0, 0, 0, 2, 0, 0, 0, 2, 2, 1, 1, 2, 2, 2, 1,
    0, 0, 0, 0, 0, 0, 0, 2, 1, 1, 2, 2, 1, 2, 2, 2,
    0, 2, 2, 2, 0, 0, 2, 2, 0, 0, 1, 2, 0, 0, 1, 1,
    0, 0, 1, 1, 0, 0, 1, 2, 0, 0, 2, 2, 0, 2, 2, 2,
    0, 1, 2, 0, 0, 1, 2, 0, 0, 1, 2, 0, 0, 1, 2, 0,
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 0, 0, 0, 0,
    0, 1, 2, 0, 1, 2, 0, 1, 2, 0, 1, 2, 0, 1, 2, 0,
    0, 1, 2, 0, 2, 0, 1, 2, 1, 2, 0, 1, 0, 1, 2, 0,
    0, 0, 1, 1, 2, 2, 0, 0, 1, 1, 2, 2, 0, 0, 1, 1,
    0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 0, 0, 0, 0, 1, 1,
    0, 1, 0, 1, 0, 1, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2,
    0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 2, 1, 2, 1, 2, 1,
    0, 0, 2, 2, 1, 1, 2, 2, 0, 0, 2, 2, 1, 1, 2, 2,
    0, 0, 2, 2, 0, 0, 1, 1, 0, 0, 2, 2, 0, 0, 1, 1,
    0, 2, 2, 0, 1, 2, 2, 1, 0, 2, 2, 0, 1, 2, 2, 1,
    0, 1, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 0, 1, 0, 1,
    0, 0, 0, 0, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1,
    0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    0, 2, 2, 2, 0, 1, 1, 1, 0, 2, 2, 2, 0, 1, 1, 1,
    0, 0, 0, 2, 1, 1, 1, 2, 0, 0, 0, 2, 1, 1, 1, 2,
    0, 0, 0, 0, 2, 1, 1, 2, 2, 1, 1, 2, 2, 1, 1, 2,
    0, 2, 2, 2, 0, 1, 1, 1, 0, 1, 1, 1, 0, 2, 2, 2,
    0, 0, 0, 2, 1, 1, 1, 2, 1, 1, 1, 2, 0, 0, 0, 2,
    0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 2, 2, 2, 2,
    0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 1, 2, 2, 1, 1, 2,
    0, 1, 1, 0, 0, 1, 1, 0, 2, 2, 2, 2, 2, 2, 2, 2,
    0, 0, 2, 2, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 2, 2,
    0, 0, 2, 2, 1, 1, 2, 2, 1, 1, 2, 2, 0, 0, 2, 2,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 1, 2,
    0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 1,
    0, 2, 2, 2, 1, 2, 2, 2, 0, 2, 2, 2, 1, 2, 2, 2,
    0, 1, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    0, 1, 1, 1, 2, 0, 1, 1, 2, 2, 0, 1, 2, 2, 2, 0,
};

// Anchor texel index per partition for the second subset (subset 0 anchor
// is always texel 0) and for the third / second subsets of 3-subset blocks.
constexpr uint8_t kAnchor2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2,
    15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6,
    6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15,
};
constexpr uint8_t kAnchor3_1[64] = {
    3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3,
    3, 3, 8, 15, 3, 3, 6, 10, 5, 8, 8, 6, 8, 5, 15, 15,
    8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15,
    3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8, 13, 15, 12, 3, 3,
};
constexpr uint8_t kAnchor3_2[64] = {
    15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8,
    15, 8, 15, 3, 15, 8, 15, 8, 3, 15, 6, 10, 15, 15, 10, 8,
    15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8,
    15, 3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3, 15, 15, 8,
};

// Little-endian 128-bit bitstream cursor. Every field is at most 8 bits wide
// and crosses at most one 64-bit word boundary.
class BitReader {
public:
    explicit BitReader(const uint8_t block[16]) {
        for (int i = 0; i < 8; ++i) lo_ |= uint64_t(block[i]) << (8 * i);
        for (int i = 0; i < 8; ++i) hi_ |= uint64_t(block[8 + i]) << (8 * i);
    }
    void skip(int bits) { pos_ += bits; }
    uint32_t get(int bits) {
        if (bits <= 0) return 0;
        const uint32_t mask = (1u << bits) - 1u;
        uint32_t v;
        if (pos_ < 64) {
            v = uint32_t(lo_ >> pos_);
            if (pos_ + bits > 64) v |= uint32_t(hi_ << (64 - pos_));
        } else {
            v = uint32_t(hi_ >> (pos_ - 64));
        }
        pos_ += bits;
        return v & mask;
    }

private:
    uint64_t lo_ = 0, hi_ = 0;
    int pos_ = 0;
};

// Replicate an n-bit endpoint value to 8 bits (n in 4..8).
inline uint32_t unquant(uint32_t v, int bits) {
    return ((v << (8 - bits)) | (v >> (2 * bits - 8))) & 0xFFu;
}
inline uint32_t unquant_p(uint32_t v, uint32_t pbit, int bits) {
    return unquant((v << 1) | pbit, bits + 1);
}
inline uint32_t interp(uint32_t a, uint32_t b, uint32_t w) {
    return (a * (64u - w) + b * w + 32u) >> 6;
}

// Modes 0 and 2: 3 subsets, RGB only (mode 0: 4-bit endpoints + per-endpoint
// p-bit, 3-bit weights, 4-bit partition; mode 2: 5-bit endpoints, 2-bit
// weights, 6-bit partition).
void decode_mode02(BitReader& br, bool mode0, uint8_t* out) {
    const int part = int(br.get(mode0 ? 4 : 6));
    const int ep_bits = mode0 ? 4 : 5;
    uint8_t ep[6][4] = {};
    for (int c = 0; c < 3; ++c)
        for (int e = 0; e < 6; ++e)
            ep[e][c] = uint8_t(br.get(ep_bits));
    if (mode0) {
        uint8_t pb[6];
        for (int e = 0; e < 6; ++e) pb[e] = uint8_t(br.get(1));
        for (int c = 0; c < 3; ++c)
            for (int e = 0; e < 6; ++e)
                ep[e][c] = uint8_t(unquant_p(ep[e][c], pb[e], ep_bits));
    } else {
        for (int c = 0; c < 3; ++c)
            for (int e = 0; e < 6; ++e)
                ep[e][c] = uint8_t(unquant(ep[e][c], ep_bits));
    }
    for (int e = 0; e < 6; ++e) ep[e][3] = 255;
    const int wbits = mode0 ? 3 : 2;
    const int wvals = 1 << wbits;
    const uint8_t* wt = mode0 ? kWeights3 : kWeights2;
    uint8_t palette[3][8][4];
    for (int s = 0; s < 3; ++s)
        for (int w = 0; w < wvals; ++w) {
            for (int c = 0; c < 3; ++c)
                palette[s][w][c] = uint8_t(interp(ep[s * 2][c], ep[s * 2 + 1][c], wt[w]));
            palette[s][w][3] = 255;
        }
    const uint8_t* part3 = kPartition3 + part * 16;
    const int anchor1 = kAnchor3_1[part];
    const int anchor2 = kAnchor3_2[part];
    for (int i = 0; i < 16; ++i) {
        const int bits = (i == 0 || i == anchor1 || i == anchor2) ? wbits - 1 : wbits;
        const int idx = int(br.get(bits));
        std::memcpy(out + i * 4, palette[part3[i]][idx], 4);
    }
}

// Modes 1, 3 and 7: 2 subsets; mode 1 RGB 6+shared p-bit / 3-bit weights,
// mode 3 RGB 7+unique p-bit / 2-bit weights, mode 7 RGBA 5+unique p-bit /
// 2-bit weights.
void decode_mode137(BitReader& br, int mode, uint8_t* out) {
    const bool m1 = mode == 1;
    const bool m7 = mode == 7;
    const int comps = m7 ? 4 : 3;
    const int ep_bits = m1 ? 6 : (m7 ? 5 : 7);
    const int part = int(br.get(6));
    uint8_t ep[4][4] = {};
    for (int c = 0; c < comps; ++c)
        for (int e = 0; e < 4; ++e)
            ep[e][c] = uint8_t(br.get(ep_bits));
    uint8_t pb[4] = {};
    if (m1) {
        pb[0] = uint8_t(br.get(1));
        pb[1] = uint8_t(br.get(1));
    } else {
        for (int e = 0; e < 4; ++e) pb[e] = uint8_t(br.get(1));
    }
    for (int c = 0; c < comps; ++c)
        for (int e = 0; e < 4; ++e)
            ep[e][c] = uint8_t(m1 ? unquant_p(ep[e][c], pb[e >> 1], ep_bits)
                                  : unquant_p(ep[e][c], pb[e], ep_bits));
    if (comps == 3)
        for (int e = 0; e < 4; ++e) ep[e][3] = 255;
    const int wbits = m1 ? 3 : 2;
    const int wvals = 1 << wbits;
    const uint8_t* wt = m1 ? kWeights3 : kWeights2;
    uint8_t palette[2][8][4];
    for (int s = 0; s < 2; ++s)
        for (int w = 0; w < wvals; ++w) {
            for (int c = 0; c < comps; ++c)
                palette[s][w][c] = uint8_t(interp(ep[s * 2][c], ep[s * 2 + 1][c], wt[w]));
            if (comps == 3) palette[s][w][3] = 255;
        }
    const uint8_t* part2 = kPartition2 + part * 16;
    const int anchor1 = kAnchor2[part];
    for (int i = 0; i < 16; ++i) {
        const int bits = (i == 0 || i == anchor1) ? wbits - 1 : wbits;
        const int idx = int(br.get(bits));
        std::memcpy(out + i * 4, palette[part2[i]][idx], 4);
    }
}

// Modes 4 and 5: 1 subset, separate color and alpha index planes. The 2-bit
// plane is stored first, then the wider plane. Mode 4: RGB 5 / A 6, planes
// of 2 and 3 bits selected by idxMode (0: color 2 / alpha 3; 1: alpha 2 /
// color 3). Mode 5: RGB 7 / A 8, both planes 2 bits (color first).
void decode_mode45(BitReader& br, int mode, uint8_t* out) {
    const int rot = int(br.get(2));
    const int idx_sel = mode == 4 ? int(br.get(1)) : 0;
    const int color_bits = mode == 4 ? 5 : 7;
    const int alpha_bits = mode == 4 ? 6 : 8;
    uint8_t ep[2][4];
    for (int c = 0; c < 4; ++c)
        for (int e = 0; e < 2; ++e)
            ep[e][c] = uint8_t(br.get(c == 3 ? alpha_bits : color_bits));
    for (int c = 0; c < 4; ++c)
        for (int e = 0; e < 2; ++e)
            ep[e][c] = uint8_t(unquant(ep[e][c], c == 3 ? alpha_bits : color_bits));
    const int cbits = mode == 4 ? (idx_sel ? 3 : 2) : 2;
    const int abits = mode == 4 ? (idx_sel ? 2 : 3) : 2;
    uint8_t cidx[16], aidx[16];
    uint8_t* first = (mode == 4 && idx_sel) ? aidx : cidx;
    uint8_t* second = (mode == 4 && idx_sel) ? cidx : aidx;
    const int fbits = (mode == 4 && idx_sel) ? abits : cbits;
    const int sbits = (mode == 4 && idx_sel) ? cbits : abits;
    for (int i = 0; i < 16; ++i) first[i] = uint8_t(br.get(i == 0 ? fbits - 1 : fbits));
    for (int i = 0; i < 16; ++i) second[i] = uint8_t(br.get(i == 0 ? sbits - 1 : sbits));
    const uint8_t* cw = cbits == 3 ? kWeights3 : kWeights2;
    const uint8_t* aw = abits == 3 ? kWeights3 : kWeights2;
    uint8_t cpal[8][3];
    uint8_t apal[8];
    const int cvals = 1 << cbits;
    const int avals = 1 << abits;
    for (int w = 0; w < cvals; ++w)
        for (int c = 0; c < 3; ++c)
            cpal[w][c] = uint8_t(interp(ep[0][c], ep[1][c], cw[w]));
    for (int w = 0; w < avals; ++w)
        apal[w] = uint8_t(interp(ep[0][3], ep[1][3], aw[w]));
    for (int i = 0; i < 16; ++i) {
        uint8_t* px = out + i * 4;
        px[0] = cpal[cidx[i]][0];
        px[1] = cpal[cidx[i]][1];
        px[2] = cpal[cidx[i]][2];
        px[3] = apal[aidx[i]];
        if (rot >= 1) std::swap(px[3], px[rot - 1]);
    }
}

// Mode 6: 1 subset, RGBA 7-bit endpoints + unique p-bit, 4-bit indices.
void decode_mode6(BitReader& br, uint8_t* out) {
    uint8_t ep[2][4];
    for (int c = 0; c < 4; ++c)
        for (int e = 0; e < 2; ++e)
            ep[e][c] = uint8_t(br.get(7));
    const uint32_t p0 = br.get(1);
    const uint32_t p1 = br.get(1);
    for (int c = 0; c < 4; ++c) {
        ep[0][c] = uint8_t(unquant_p(ep[0][c], p0, 7));
        ep[1][c] = uint8_t(unquant_p(ep[1][c], p1, 7));
    }
    uint8_t palette[16][4];
    for (int w = 0; w < 16; ++w)
        for (int c = 0; c < 4; ++c)
            palette[w][c] = uint8_t(interp(ep[0][c], ep[1][c], kWeights4[w]));
    for (int i = 0; i < 16; ++i) {
        const int bits = i == 0 ? 3 : 4;
        std::memcpy(out + i * 4, palette[br.get(bits)], 4);
    }
}

} // namespace

bool bc7_decode_block(const uint8_t block[16], uint8_t out_rgba[64]) {
    const uint8_t first = block[0];
    if (first == 0) {
        // Mode 8 (reserved): the hardware returns an all-zero block.
        std::memset(out_rgba, 0, 64);
        return false;
    }
    int mode = 0;
    while ((first & (1u << mode)) == 0) ++mode;
    BitReader br(block);
    br.skip(mode + 1);
    switch (mode) {
        case 0: decode_mode02(br, true, out_rgba); break;
        case 1: decode_mode137(br, 1, out_rgba); break;
        case 2: decode_mode02(br, false, out_rgba); break;
        case 3: decode_mode137(br, 3, out_rgba); break;
        case 4: decode_mode45(br, 4, out_rgba); break;
        case 5: decode_mode45(br, 5, out_rgba); break;
        case 6: decode_mode6(br, out_rgba); break;
        default: decode_mode137(br, 7, out_rgba); break;
    }
    return true;
}

bool bc7_decode_image(const uint8_t* src, size_t src_size, int width, int height,
                      uint8_t* out_rgba, size_t out_pitch) {
    if (!src || !out_rgba || width <= 0 || height <= 0 || (width & 3) || (height & 3))
        return false;
    const size_t bw = size_t(width) / 4;
    const size_t bh = size_t(height) / 4;
    if (src_size / 16 < bw * bh) return false;
    const size_t min_pitch = size_t(width) * 4;
    if (out_pitch == 0) out_pitch = min_pitch;
    if (out_pitch < min_pitch) return false;
    for (size_t by = 0; by < bh; ++by) {
        for (size_t bx = 0; bx < bw; ++bx) {
            uint8_t px[64];
            bc7_decode_block(src + (by * bw + bx) * 16, px);
            for (int ty = 0; ty < 4; ++ty)
                std::memcpy(out_rgba + (by * 4 + size_t(ty)) * out_pitch + bx * 16,
                            px + ty * 16, 16);
        }
    }
    return true;
}

} // namespace nimbus::emote
