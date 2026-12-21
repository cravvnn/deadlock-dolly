#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Self-contained, bounds-checked Source 2 `.vtex_c` low-mip decoder and
// portrait-card framer for offline asset-browser thumbnails.
//
// Supports BC7 (fmt 20, modes 0..7), BC1/DXT1 (fmt 1), BC3/DXT5 (fmt 2),
// RGBA8888 (fmt 17), BGRA8888 (fmt 28), and LZ4-compressed mips (extra type 4).
// Always decodes only the single mip closest to `max_dim` from the smallest-to-
// largest mip chain, so a prefix-only VPK read (~32-48 KB) decodes a 128x128
// albedo texture in < 1 ms without reading multi-megabyte full-res mips.
namespace dolly::vtex {

struct DecodedImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;
};

bool decode_vtex_mip(const std::uint8_t* data, std::size_t size,
                     std::uint32_t max_dim, DecodedImage& out) noexcept;

bool render_portrait_card(const std::uint8_t* vtex_data, std::size_t vtex_size,
                          std::uint32_t out_w, std::uint32_t out_h,
                          std::uint8_t* out_rgba) noexcept;

namespace detail {

void decode_bc1_block(const std::uint8_t block[8], std::uint8_t out_rgba[64]) noexcept;
void decode_bc3_block(const std::uint8_t block[16], std::uint8_t out_rgba[64]) noexcept;
void decode_bc7_block(const std::uint8_t block[16], std::uint8_t out_rgba[64]) noexcept;

}
}
