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
    std::vector<std::uint8_t> rgba;  // width * height * 4, top-down RGBA8
};

// Decodes one mip level <= `max_dim` (or the smallest available mip) from a
// `.vtex_c` buffer (which may be a bounded prefix of the full VPK entry).
// Returns false if the header or chosen mip is unsupported or truncated.
bool decode_vtex_mip(const std::uint8_t* data, std::size_t size,
                     std::uint32_t max_dim, DecodedImage& out) noexcept;

// Decodes a Source 2 `.vtex_c` portrait card (or square icon) and crops/scales
// it cleanly into a rounded-corner `out_w x out_h` RGBA8 thumbnail.
bool render_portrait_card(const std::uint8_t* vtex_data, std::size_t vtex_size,
                          std::uint32_t out_w, std::uint32_t out_h,
                          std::uint8_t* out_rgba) noexcept;

namespace detail {

// Block decoders exposed for deterministic unit tests (4x4 RGBA8 output, stride 16).
void decode_bc1_block(const std::uint8_t block[8], std::uint8_t out_rgba[64]) noexcept;
void decode_bc3_block(const std::uint8_t block[16], std::uint8_t out_rgba[64]) noexcept;
void decode_bc7_block(const std::uint8_t block[16], std::uint8_t out_rgba[64]) noexcept;

}  // namespace detail
}  // namespace dolly::vtex
