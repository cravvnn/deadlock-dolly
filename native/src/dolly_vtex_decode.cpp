#include "dolly_vtex_decode.hpp"
#include "dolly_vmdl_thumb.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dolly::vtex {
namespace {

inline std::uint16_t rd_u16(const std::uint8_t* p) noexcept {
    return std::uint16_t(p[0]) | (std::uint16_t(p[1]) << 8);
}

inline std::uint32_t rd_u32(const std::uint8_t* p) noexcept {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
           (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}

inline std::uint8_t expand5(std::uint32_t v) noexcept {
    return static_cast<std::uint8_t>((v << 3) | (v >> 2));
}

inline std::uint8_t expand6(std::uint32_t v) noexcept {
    return static_cast<std::uint8_t>((v << 2) | (v >> 4));
}

void decode_bc1_impl(const std::uint8_t block[8], std::uint8_t out_rgba[64],
                     bool force_four_color) noexcept {
    const std::uint16_t c0 = rd_u16(block);
    const std::uint16_t c1 = rd_u16(block + 2);
    std::uint8_t pal[4][4]{};
    pal[0][0] = expand5((c0 >> 11) & 31u);
    pal[0][1] = expand6((c0 >> 5) & 63u);
    pal[0][2] = expand5(c0 & 31u);
    pal[0][3] = 255;
    pal[1][0] = expand5((c1 >> 11) & 31u);
    pal[1][1] = expand6((c1 >> 5) & 63u);
    pal[1][2] = expand5(c1 & 31u);
    pal[1][3] = 255;
    if (force_four_color || c0 > c1) {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = static_cast<std::uint8_t>((2 * pal[0][ch] + pal[1][ch] + 1) / 3);
            pal[3][ch] = static_cast<std::uint8_t>((pal[0][ch] + 2 * pal[1][ch] + 1) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = static_cast<std::uint8_t>((pal[0][ch] + pal[1][ch]) / 2);
            pal[3][ch] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    const std::uint32_t bits = rd_u32(block + 4);
    for (int i = 0; i < 16; ++i) {
        const std::uint32_t idx = (bits >> (i * 2)) & 3u;
        std::memcpy(out_rgba + i * 4, pal[idx], 4);
    }
}

void decode_bc3_impl(const std::uint8_t block[16], std::uint8_t out_rgba[64]) noexcept {
    decode_bc1_impl(block + 8, out_rgba, true);
    std::uint8_t alpha[8]{};
    alpha[0] = block[0];
    alpha[1] = block[1];
    if (alpha[0] > alpha[1]) {
        for (int i = 1; i <= 6; ++i)
            alpha[i + 1] = static_cast<std::uint8_t>(((7 - i) * alpha[0] + i * alpha[1] + 3) / 7);
    } else {
        for (int i = 1; i <= 4; ++i)
            alpha[i + 1] = static_cast<std::uint8_t>(((5 - i) * alpha[0] + i * alpha[1] + 2) / 5);
        alpha[6] = 0;
        alpha[7] = 255;
    }
    std::uint64_t abits = 0;
    for (int i = 0; i < 6; ++i)
        abits |= static_cast<std::uint64_t>(block[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) {
        const std::uint32_t idx = static_cast<std::uint32_t>((abits >> (i * 3)) & 7u);
        out_rgba[i * 4 + 3] = alpha[idx];
    }
}

// ----- Spec-exact BC7 decoder (Khronos / Direct3D 11 BC7 modes 0..7) --------

struct BitReader {
    const std::uint8_t* data;
    std::uint32_t pos = 0;

    std::uint32_t read(std::uint32_t count) noexcept {
        if (count == 0)
            return 0;
        std::uint32_t value = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t bit = (data[pos >> 3] >> (pos & 7u)) & 1u;
            value |= bit << i;
            ++pos;
        }
        return value;
    }
};

// Standard Khronos BC7 2-subset partition table (64 x 16 bits, 1 bit per texel).
constexpr std::uint16_t kPartition2[64] = {
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80,
    0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
    0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE,
    0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
    0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A,
    0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
    0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C,
    0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22,
};

// Standard Khronos BC7 3-subset partition table (64 x 32 bits, 2 bits per texel).
constexpr std::uint32_t kPartition3[64] = {
    0xAA685050u, 0x6A5A5040u, 0x5A5A4200u, 0x5450A0A8u, 0xA5A50000u, 0xA0A05050u, 0x5555A0A0u, 0x5A5A5050u,
    0xAA550000u, 0xAA555500u, 0xAAAA5500u, 0x90909090u, 0x94949494u, 0xA4A4A4A4u, 0xA9A59450u, 0x2A0A4250u,
    0xA5945040u, 0x0A425054u, 0xA5A5A500u, 0x55A0A0A0u, 0xA8A85454u, 0x6A6A4040u, 0xA4A45000u, 0x1A1A0500u,
    0x0050A4A4u, 0xAAA59090u, 0x14696914u, 0x69691400u, 0xA08585A0u, 0xAA821414u, 0x50A4A450u, 0x6A5A0200u,
    0xA9A58000u, 0x5090A0A8u, 0xA8A09050u, 0x24242424u, 0x00AA5500u, 0x24924924u, 0x24499224u, 0x50A50A50u,
    0x500AA550u, 0xAAAA4444u, 0x66660000u, 0xA5A0A5A0u, 0x50A050A0u, 0x69286928u, 0x44AAAA44u, 0x66666600u,
    0xAA444444u, 0x54A854A8u, 0x95809580u, 0x96969600u, 0xA85454A8u, 0x80959580u, 0xAA141414u, 0x96960000u,
    0xAAAA1414u, 0xA05050A0u, 0xA0A5A5A0u, 0x96000000u, 0x40804080u, 0xA9A8A9A8u, 0xAAAAAA44u, 0x2A4A5254u,
};

constexpr std::uint8_t kAnchor2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15,  2,  8,  2,  2,  8,  8, 15,  2,  8,  2,  2,  8,  8,  2,  2,
    15, 15,  6,  8,  2,  8, 15, 15,  2,  8,  2,  2,  2, 15, 15,  6,
     6,  2,  6,  8, 15, 15,  2,  2, 15, 15, 15, 15, 15,  2,  2, 15,
};

constexpr std::uint8_t kAnchor3a[64] = {
     3,  3, 15, 15,  8,  3, 15, 15,  8,  8,  6,  6,  6,  5,  3,  3,
     3,  3,  8, 15,  3,  3,  6, 10,  5,  8,  8,  6,  8,  5, 15, 15,
     8, 15,  3,  5,  6, 10,  8, 15, 15,  3, 15,  5, 15, 15, 15, 15,
     3, 15,  5,  5,  5,  8,  5, 10,  5, 10,  8, 13, 15, 12,  3,  3,
};

constexpr std::uint8_t kAnchor3b[64] = {
    15,  8,  8,  3, 15, 15,  3,  8, 15, 15, 15, 15, 15, 15, 15,  8,
    15,  8, 15,  3, 15,  8, 15,  8,  3, 15,  6, 10, 15, 15, 10,  8,
    15,  3, 15, 10, 10,  8,  9, 10,  6, 15,  8, 15,  3,  6,  6,  8,
    15,  3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,  3, 15, 15,  8,
};

constexpr std::uint8_t kWeights2[4] = {0, 21, 43, 64};
constexpr std::uint8_t kWeights3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
constexpr std::uint8_t kWeights4[16] = {
    0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64,
};

struct Bc7Mode {
    std::uint8_t subsets;
    std::uint8_t part_bits;
    std::uint8_t rot_bits;
    std::uint8_t isel_bits;
    std::uint8_t color_bits;
    std::uint8_t alpha_bits;
    std::uint8_t ep_pbits;
    std::uint8_t sp_pbits;
    std::uint8_t idx_bits;
    std::uint8_t idx2_bits;
};

constexpr Bc7Mode kBc7Modes[8] = {
    {3, 4, 0, 0, 4, 0, 1, 0, 3, 0},  // mode 0
    {2, 6, 0, 0, 6, 0, 0, 1, 3, 0},  // mode 1
    {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},  // mode 2
    {2, 6, 0, 0, 7, 0, 1, 0, 2, 0},  // mode 3
    {1, 0, 2, 1, 5, 6, 0, 0, 2, 3},  // mode 4
    {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},  // mode 5
    {1, 0, 0, 0, 7, 7, 1, 0, 4, 0},  // mode 6
    {2, 6, 0, 0, 5, 5, 1, 0, 2, 0},  // mode 7
};

inline std::uint8_t unquantize(std::uint32_t v, std::uint32_t bits) noexcept {
    if (bits >= 8)
        return static_cast<std::uint8_t>(v);
    v <<= (8u - bits);
    return static_cast<std::uint8_t>(v | (v >> bits));
}

inline std::uint8_t bc7_interp(std::uint8_t e0, std::uint8_t e1,
                               std::uint32_t idx, std::uint32_t bits) noexcept {
    const std::uint32_t w = bits == 2 ? kWeights2[idx & 3u]
                          : bits == 3 ? kWeights3[idx & 7u]
                                      : kWeights4[idx & 15u];
    return static_cast<std::uint8_t>(((64u - w) * e0 + w * e1 + 32u) >> 6);
}

void decode_bc7_impl(const std::uint8_t block[16], std::uint8_t out_rgba[64]) noexcept {
    BitReader br{block, 0};
    int mode_idx = -1;
    for (int m = 0; m < 8; ++m) {
        if (br.read(1)) {
            mode_idx = m;
            break;
        }
    }
    if (mode_idx < 0) {
        std::memset(out_rgba, 0, 64);
        return;
    }
    const Bc7Mode& m = kBc7Modes[mode_idx];
    const std::uint32_t part = br.read(m.part_bits);
    const std::uint32_t rot = br.read(m.rot_bits);
    const std::uint32_t isel = br.read(m.isel_bits);

    const int n_ep = m.subsets * 2;
    std::uint32_t ep[6][4]{};  // [subset*2 + end][r,g,b,a]
    for (int ch = 0; ch < 3; ++ch)
        for (int e = 0; e < n_ep; ++e)
            ep[e][ch] = br.read(m.color_bits);
    if (m.alpha_bits > 0) {
        for (int e = 0; e < n_ep; ++e)
            ep[e][3] = br.read(m.alpha_bits);
    } else {
        for (int e = 0; e < n_ep; ++e)
            ep[e][3] = 255;
    }

    std::uint32_t cbits = m.color_bits;
    std::uint32_t abits = m.alpha_bits;
    if (m.ep_pbits) {
        for (int e = 0; e < n_ep; ++e) {
            const std::uint32_t p = br.read(1);
            for (int ch = 0; ch < 3; ++ch)
                ep[e][ch] = (ep[e][ch] << 1) | p;
            if (m.alpha_bits > 0)
                ep[e][3] = (ep[e][3] << 1) | p;
        }
        ++cbits;
        if (m.alpha_bits > 0)
            ++abits;
    } else if (m.sp_pbits) {
        for (int s = 0; s < m.subsets; ++s) {
            const std::uint32_t p = br.read(1);
            for (int end = 0; end < 2; ++end) {
                for (int ch = 0; ch < 3; ++ch)
                    ep[s * 2 + end][ch] = (ep[s * 2 + end][ch] << 1) | p;
            }
        }
        ++cbits;
    }

    std::uint8_t uep[6][4]{};
    for (int e = 0; e < n_ep; ++e) {
        for (int ch = 0; ch < 3; ++ch)
            uep[e][ch] = unquantize(ep[e][ch], cbits);
        uep[e][3] = m.alpha_bits > 0 ? unquantize(ep[e][3], abits) : 255;
    }

    auto subset_of = [&](int i) noexcept -> int {
        if (m.subsets == 1)
            return 0;
        if (m.subsets == 2)
            return (kPartition2[part & 63u] >> i) & 1;
        return (kPartition3[part & 63u] >> (i * 2)) & 3;
    };
    auto is_anchor = [&](int i) noexcept -> bool {
        if (i == 0)
            return true;
        if (m.subsets == 2)
            return i == kAnchor2[part & 63u];
        if (m.subsets == 3)
            return i == kAnchor3a[part & 63u] || i == kAnchor3b[part & 63u];
        return false;
    };

    std::uint32_t idx1[16]{};
    std::uint32_t idx2[16]{};
    for (int i = 0; i < 16; ++i)
        idx1[i] = br.read(is_anchor(i) ? (m.idx_bits - 1u) : m.idx_bits);
    if (m.idx2_bits > 0) {
        for (int i = 0; i < 16; ++i)
            idx2[i] = br.read(i == 0 ? (m.idx2_bits - 1u) : m.idx2_bits);
    }

    for (int i = 0; i < 16; ++i) {
        const int s = subset_of(i);
        const std::uint8_t* e0 = uep[s * 2];
        const std::uint8_t* e1 = uep[s * 2 + 1];
        std::uint32_t c_idx = idx1[i];
        std::uint32_t c_bits = m.idx_bits;
        std::uint32_t a_idx = idx1[i];
        std::uint32_t a_bits = m.idx_bits;
        if (m.idx2_bits > 0) {
            if (isel == 0) {
                a_idx = idx2[i];
                a_bits = m.idx2_bits;
            } else {
                c_idx = idx2[i];
                c_bits = m.idx2_bits;
            }
        }
        std::uint8_t px[4]{
            bc7_interp(e0[0], e1[0], c_idx, c_bits),
            bc7_interp(e0[1], e1[1], c_idx, c_bits),
            bc7_interp(e0[2], e1[2], c_idx, c_bits),
            m.alpha_bits > 0 ? bc7_interp(e0[3], e1[3], a_idx, a_bits) : std::uint8_t(255),
        };
        if (rot == 1)
            std::swap(px[0], px[3]);
        else if (rot == 2)
            std::swap(px[1], px[3]);
        else if (rot == 3)
            std::swap(px[2], px[3]);
        std::memcpy(out_rgba + i * 4, px, 4);
    }
}

// Bytes required for one 2D mip of size (mw, mh) in format `fmt`.
std::size_t mip_byte_size(std::uint32_t mw, std::uint32_t mh, std::uint8_t fmt) noexcept {
    if (fmt == 1) {  // DXT1 / BC1: 8 bytes per 4x4 block
        const std::size_t bx = std::max<std::size_t>(1, (mw + 3u) / 4u);
        const std::size_t by = std::max<std::size_t>(1, (mh + 3u) / 4u);
        return bx * by * 8u;
    }
    if (fmt == 2 || fmt == 20) {  // DXT5 / BC3 or BC7: 16 bytes per 4x4 block
        const std::size_t bx = std::max<std::size_t>(1, (mw + 3u) / 4u);
        const std::size_t by = std::max<std::size_t>(1, (mh + 3u) / 4u);
        return bx * by * 16u;
    }
    if (fmt == 17 || fmt == 28) {  // RGBA8888 / BGRA8888
        return static_cast<std::size_t>(mw) * mh * 4u;
    }
    return 0;
}

bool decode_mip_pixels(const std::uint8_t* src, std::size_t src_size,
                       std::uint32_t mw, std::uint32_t mh, std::uint8_t fmt,
                       DecodedImage& out) noexcept {
    const std::size_t expected = mip_byte_size(mw, mh, fmt);
    if (expected == 0 || src_size < expected || mw == 0 || mh == 0 || mw > 512 || mh > 512)
        return false;
    try {
        out.width = mw;
        out.height = mh;
        out.rgba.assign(static_cast<std::size_t>(mw) * mh * 4u, 255);
    } catch (...) {
        return false;
    }
    if (fmt == 17) {  // RGBA8888
        std::memcpy(out.rgba.data(), src, expected);
        return true;
    }
    if (fmt == 28) {  // BGRA8888 -> RGBA8888
        const std::size_t count = static_cast<std::size_t>(mw) * mh;
        for (std::size_t i = 0; i < count; ++i) {
            out.rgba[i * 4 + 0] = src[i * 4 + 2];
            out.rgba[i * 4 + 1] = src[i * 4 + 1];
            out.rgba[i * 4 + 2] = src[i * 4 + 0];
            out.rgba[i * 4 + 3] = src[i * 4 + 3];
        }
        return true;
    }
    const std::size_t bx = std::max<std::size_t>(1, (mw + 3u) / 4u);
    const std::size_t by = std::max<std::size_t>(1, (mh + 3u) / 4u);
    const std::size_t bstride = fmt == 1 ? 8u : 16u;
    std::uint8_t block_rgba[64]{};
    for (std::size_t ty = 0; ty < by; ++ty) {
        for (std::size_t tx = 0; tx < bx; ++tx) {
            const std::uint8_t* blk = src + (ty * bx + tx) * bstride;
            if (fmt == 1)
                decode_bc1_impl(blk, block_rgba, false);
            else if (fmt == 2)
                decode_bc3_impl(blk, block_rgba);
            else
                decode_bc7_impl(blk, block_rgba);
            for (std::size_t py = 0; py < 4; ++py) {
                const std::uint32_t y = static_cast<std::uint32_t>(ty * 4 + py);
                if (y >= mh)
                    break;
                for (std::size_t px = 0; px < 4; ++px) {
                    const std::uint32_t x = static_cast<std::uint32_t>(tx * 4 + px);
                    if (x >= mw)
                        break;
                    std::memcpy(out.rgba.data() + (static_cast<std::size_t>(y) * mw + x) * 4u,
                                block_rgba + (py * 4 + px) * 4u, 4);
                }
            }
        }
    }
    return true;
}

}  // namespace

bool decode_vtex_mip(const std::uint8_t* data, std::size_t size,
                     std::uint32_t max_dim, DecodedImage& out) noexcept {
    if (!data || size < 64 || max_dim < 4 || max_dim > 512)
        return false;
    // Source 2 compiled resource header v12.
    const std::uint32_t payload = rd_u32(data + 0);
    const std::uint16_t header_ver = rd_u16(data + 4);
    const std::uint16_t res_ver = rd_u16(data + 6);
    if (header_ver != 12 || res_ver != 1 || payload > size || payload < 16)
        return false;
    const std::uint32_t table_rel = rd_u32(data + 8);
    const std::uint32_t block_count = rd_u32(data + 12);
    if (block_count == 0 || block_count > 64)
        return false;
    const std::size_t table = 8u + table_rel;
    if (table > payload || static_cast<std::size_t>(block_count) * 12u > payload - table)
        return false;

    std::size_t data_off = 0;
    std::size_t data_len = 0;
    for (std::uint32_t i = 0; i < block_count; ++i) {
        const std::size_t row = table + static_cast<std::size_t>(i) * 12u;
        if (rd_u32(data + row) == 0x41544144u) {  // 'DATA'
            const std::uint32_t rel = rd_u32(data + row + 4);
            const std::uint32_t len = rd_u32(data + row + 8);
            if (row + 4 + rel > payload || len > payload - (row + 4 + rel))
                return false;
            data_off = row + 4 + rel;
            data_len = len;
            break;
        }
    }
    if (data_len < 40)
        return false;
    const std::uint16_t vtex_ver = rd_u16(data + data_off);
    if (vtex_ver != 1)
        return false;
    const std::uint32_t width = rd_u16(data + data_off + 20);
    const std::uint32_t height = rd_u16(data + data_off + 22);
    const std::uint32_t depth = rd_u16(data + data_off + 24);
    const std::uint8_t fmt = data[data_off + 26];
    const std::uint8_t mips = data[data_off + 27];
    if (width == 0 || height == 0 || depth > 1 || mips == 0 || mips > 16)
        return false;
    if (fmt != 1 && fmt != 2 && fmt != 17 && fmt != 20 && fmt != 28)
        return false;

    // Optional extra data: check for LZ4-compressed mips (extra type == 4).
    bool lz4_mips = false;
    std::vector<std::uint32_t> compressed_sizes;
    const std::uint32_t extra_rel = rd_u32(data + data_off + 32);
    const std::uint32_t extra_cnt = rd_u32(data + data_off + 36);
    if (extra_cnt > 0 && extra_cnt <= 16) {
        const std::size_t extra_base = data_off + 32u + extra_rel;
        if (extra_base <= payload && static_cast<std::size_t>(extra_cnt) * 12u <= payload - extra_base) {
            for (std::uint32_t e = 0; e < extra_cnt; ++e) {
                const std::size_t erow = extra_base + static_cast<std::size_t>(e) * 12u;
                const std::uint32_t etype = rd_u32(data + erow);
                const std::uint32_t eoff_rel = rd_u32(data + erow + 4);
                const std::uint32_t esize = rd_u32(data + erow + 8);
                if (etype == 4u && esize >= 12) {
                    const std::size_t epos = erow + 4u + eoff_rel;
                    if (epos <= payload && esize <= payload - epos) {
                        const std::uint32_t compressed_flag = rd_u32(data + epos);
                        const std::uint32_t mip_arr_rel = rd_u32(data + epos + 4);
                        const std::uint32_t mip_arr_cnt = rd_u32(data + epos + 8);
                        if (compressed_flag != 0 && mip_arr_cnt == mips) {
                            const std::size_t arr = epos + 4u + mip_arr_rel;
                            if (arr <= payload &&
                                static_cast<std::size_t>(mip_arr_cnt) * 4u <= payload - arr) {
                                try {
                                    compressed_sizes.resize(mips);
                                    for (std::uint32_t m = 0; m < mips; ++m)
                                        compressed_sizes[m] = rd_u32(data + arr + m * 4u);
                                    lz4_mips = true;
                                } catch (...) {
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Mips are stored smallest-to-largest: index m = mips-1 (smallest) down to 0 (largest).
    // Walk from smallest mip upward and pick the largest mip with max(w, h) <= max_dim
    // that fits completely inside [payload, size].
    std::size_t cursor = payload;
    int chosen_m = -1;
    std::size_t chosen_off = 0;
    std::size_t chosen_stored = 0;
    std::uint32_t chosen_w = 0, chosen_h = 0;

    for (int m = int(mips) - 1; m >= 0; --m) {
        const std::uint32_t mw = std::max<std::uint32_t>(1, width >> m);
        const std::uint32_t mh = std::max<std::uint32_t>(1, height >> m);
        const std::size_t raw_bytes = mip_byte_size(mw, mh, fmt);
        if (raw_bytes == 0)
            return false;
        const std::size_t stored = lz4_mips ? compressed_sizes[std::size_t(m)] : raw_bytes;
        if (cursor > size || stored > size - cursor)
            break;
        const bool within = std::max(mw, mh) <= max_dim;
        if (chosen_m < 0 || within) {
            chosen_m = m;
            chosen_off = cursor;
            chosen_stored = stored;
            chosen_w = mw;
            chosen_h = mh;
        }
        cursor += stored;
        if (within && std::max(mw, mh) == max_dim)
            break;
        if (!within && chosen_m >= 0)
            break;
    }
    if (chosen_m < 0 || chosen_w == 0 || chosen_h == 0)
        return false;

    const std::size_t raw_bytes = mip_byte_size(chosen_w, chosen_h, fmt);
    if (lz4_mips && chosen_stored < raw_bytes) {
        std::vector<std::uint8_t> decompressed;
        try {
            decompressed.resize(raw_bytes);
        } catch (...) {
            return false;
        }
        if (!vmdl::detail::lz4_block_decompress(data + chosen_off, chosen_stored,
                                                decompressed.data(), decompressed.size()))
            return false;
        return decode_mip_pixels(decompressed.data(), decompressed.size(),
                                 chosen_w, chosen_h, fmt, out);
    }
    return decode_mip_pixels(data + chosen_off, chosen_stored, chosen_w, chosen_h, fmt, out);
}

bool render_portrait_card(const std::uint8_t* vtex_data, std::size_t vtex_size,
                          std::uint32_t out_w, std::uint32_t out_h,
                          std::uint8_t* out_rgba) noexcept {
    if (!vtex_data || vtex_size < 64 || !out_rgba || out_w < 8 || out_h < 8 ||
        out_w > 1024 || out_h > 1024)
        return false;
    DecodedImage img;
    // Portrait cards are 280x380 (mip 1 is 140x190) and small icons are 128x128:
    // requesting max_dim=256 picks 140x190 (fast, zero full-res read) or 128x128.
    if (!decode_vtex_mip(vtex_data, vtex_size, 256, img) || img.width < 16 || img.height < 16)
        return false;

    // Crop to square: for vertical hero cards (h > w), bias near the top
    // (10% down from top edge) so the hero's head & bust frame cleanly.
    const float sw = static_cast<float>(img.width);
    const float sh = static_cast<float>(img.height);
    float crop_x = 0.0f, crop_y = 0.0f, crop_w = sw, crop_h = sh;
    if (sh > sw * 1.05f) {
        crop_w = sw;
        crop_h = sw;
        crop_y = std::min(sh - crop_h, (sh - crop_h) * 0.12f);
    } else if (sw > sh * 1.05f) {
        crop_w = sh;
        crop_h = sh;
        crop_x = (sw - crop_w) * 0.5f;
    }

    // Subtle dark studio card backdrop behind any transparent icon margins.
    const float corner_radius =
        std::min(10.0f, std::min(static_cast<float>(out_w), static_cast<float>(out_h)) * 0.25f);
    for (std::uint32_t y = 0; y < out_h; ++y) {
        const float v0 = crop_y + (static_cast<float>(y) / static_cast<float>(out_h)) * crop_h;
        const float v1 = crop_y + (static_cast<float>(y + 1) / static_cast<float>(out_h)) * crop_h;
        const float bg_t = static_cast<float>(y) / static_cast<float>(std::max<std::uint32_t>(1, out_h - 1));
        const float bg_r = 22.0f + (15.0f - 22.0f) * bg_t;
        const float bg_g = 24.0f + (16.0f - 24.0f) * bg_t;
        const float bg_b = 29.0f + (19.0f - 29.0f) * bg_t;
        for (std::uint32_t x = 0; x < out_w; ++x) {
            const float u0 = crop_x + (static_cast<float>(x) / static_cast<float>(out_w)) * crop_w;
            const float u1 = crop_x + (static_cast<float>(x + 1) / static_cast<float>(out_w)) * crop_w;
            // 2x2 stratified bilinear area sample for crisp downsampling.
            float acc[4]{};
            for (int sy = 0; sy < 2; ++sy) {
                const float fy = v0 + (static_cast<float>(sy) + 0.5f) * 0.5f * (v1 - v0) - 0.5f;
                const int iy0 = std::clamp(static_cast<int>(std::floor(fy)), 0, int(img.height) - 1);
                const int iy1 = std::min(iy0 + 1, int(img.height) - 1);
                const float wy = std::clamp(fy - static_cast<float>(iy0), 0.0f, 1.0f);
                for (int sx = 0; sx < 2; ++sx) {
                    const float fx = u0 + (static_cast<float>(sx) + 0.5f) * 0.5f * (u1 - u0) - 0.5f;
                    const int ix0 = std::clamp(static_cast<int>(std::floor(fx)), 0, int(img.width) - 1);
                    const int ix1 = std::min(ix0 + 1, int(img.width) - 1);
                    const float wx = std::clamp(fx - static_cast<float>(ix0), 0.0f, 1.0f);
                    const std::uint8_t* p00 = img.rgba.data() + (static_cast<std::size_t>(iy0) * img.width + ix0) * 4u;
                    const std::uint8_t* p10 = img.rgba.data() + (static_cast<std::size_t>(iy0) * img.width + ix1) * 4u;
                    const std::uint8_t* p01 = img.rgba.data() + (static_cast<std::size_t>(iy1) * img.width + ix0) * 4u;
                    const std::uint8_t* p11 = img.rgba.data() + (static_cast<std::size_t>(iy1) * img.width + ix1) * 4u;
                    const float w00 = (1.0f - wx) * (1.0f - wy);
                    const float w10 = wx * (1.0f - wy);
                    const float w01 = (1.0f - wx) * wy;
                    const float w11 = wx * wy;
                    for (int ch = 0; ch < 4; ++ch)
                        acc[ch] += w00 * p00[ch] + w10 * p10[ch] + w01 * p01[ch] + w11 * p11[ch];
                }
            }
            const float sr = acc[0] * 0.25f;
            const float sg = acc[1] * 0.25f;
            const float sb = acc[2] * 0.25f;
            const float sa = std::clamp(acc[3] * (0.25f / 255.0f), 0.0f, 1.0f);
            const float r = sr * sa + bg_r * (1.0f - sa);
            const float g = sg * sa + bg_g * (1.0f - sa);
            const float b = sb * sa + bg_b * (1.0f - sa);

            const float cx = std::clamp(static_cast<float>(x) + 0.5f, corner_radius,
                                        static_cast<float>(out_w) - corner_radius);
            const float cy = std::clamp(static_cast<float>(y) + 0.5f, corner_radius,
                                        static_cast<float>(out_h) - corner_radius);
            const float dist = std::sqrt((static_cast<float>(x) + 0.5f - cx) *
                                             (static_cast<float>(x) + 0.5f - cx) +
                                         (static_cast<float>(y) + 0.5f - cy) *
                                             (static_cast<float>(y) + 0.5f - cy));
            const float alpha = std::clamp(corner_radius + 0.5f - dist, 0.0f, 1.0f);
            const std::size_t dst = (static_cast<std::size_t>(y) * out_w + x) * 4u;
            out_rgba[dst + 0] = static_cast<std::uint8_t>(std::clamp(r + 0.5f, 0.0f, 255.0f));
            out_rgba[dst + 1] = static_cast<std::uint8_t>(std::clamp(g + 0.5f, 0.0f, 255.0f));
            out_rgba[dst + 2] = static_cast<std::uint8_t>(std::clamp(b + 0.5f, 0.0f, 255.0f));
            out_rgba[dst + 3] = static_cast<std::uint8_t>(alpha * 255.0f + 0.5f);
        }
    }
    return true;
}

namespace detail {
void decode_bc1_block(const std::uint8_t block[8], std::uint8_t out_rgba[64]) noexcept {
    decode_bc1_impl(block, out_rgba, false);
}
void decode_bc3_block(const std::uint8_t block[16], std::uint8_t out_rgba[64]) noexcept {
    decode_bc3_impl(block, out_rgba);
}
void decode_bc7_block(const std::uint8_t block[16], std::uint8_t out_rgba[64]) noexcept {
    decode_bc7_impl(block, out_rgba);
}
}  // namespace detail

}  // namespace dolly::vtex
