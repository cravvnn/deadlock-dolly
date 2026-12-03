#pragma once

#include <cstddef>
#include <cstdint>

// Self-contained Source 2 ``.vmdl_c`` thumbnail renderer: resource block
// reader, binary KV3, LZ4, MeshOptimizer and `.vtex_c` low-mip decoders plus
// a shaded/textured software rasterizer. No third-party library, no Direct3D
// and no game module is touched; every read is bounded against the supplied
// buffers.
namespace dolly::vmdl {

struct RenderStats {
    std::uint32_t vertices = 0;
    std::uint32_t triangles = 0;
    std::uint32_t drawn_triangles = 0;
    bool meshopt = false;
    bool textured = false;
};

struct MaterialTexture {
    const char* material = nullptr;    // material path as referenced by the mesh
    const std::uint8_t* rgba = nullptr;  // width * height * 4 RGBA8, top-down (may be null for tint-only)
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    float tint[3] = {1.0f, 1.0f, 1.0f};
};

// Renders a lit clay RGBA thumbnail (``width * height * 4`` bytes, top-down).
// Returns true when a mesh was decoded and drawn. Never throws.
bool render_thumbnail(const std::uint8_t* data, std::size_t size,
                      std::uint32_t width, std::uint32_t height,
                      std::uint8_t* out_rgba,
                      RenderStats* stats = nullptr) noexcept;

// Renders a textured RGBA thumbnail using caller-supplied per-material low-mip
// albedo textures (falling back cleanly to lit clay for untextured draw calls).
bool render_thumbnail_textured(const std::uint8_t* data, std::size_t size,
                               const MaterialTexture* textures,
                               std::size_t texture_count,
                               std::uint32_t width, std::uint32_t height,
                               std::uint8_t* out_rgba,
                               RenderStats* stats = nullptr) noexcept;

// Extracts unique visible material names (newline-separated ASCII, NUL-terminated)
// from a `.vmdl_c` without decoding vertex/index buffers. Returns byte count written
// (excluding NUL), or 0 when none are found.
std::size_t extract_vmdl_materials(const std::uint8_t* data, std::size_t size,
                                   char* out_buf, std::size_t out_cap) noexcept;

// Extracts the primary color texture path (`g_tColor`, `.vtex`) and optional
// `g_vColorTint` RGB multiplier from a compiled `.vmat_c`. Returns true if a
// color texture path or non-default tint was found.
bool extract_vmat_color(const std::uint8_t* vmat_data, std::size_t vmat_size,
                        char* out_path, std::size_t out_cap,
                        float out_tint[3]) noexcept;

namespace detail {

// Standard LZ4 block decompression (no frame header).
bool lz4_block_decompress(const std::uint8_t* source, std::size_t source_size,
                          std::uint8_t* destination,
                          std::size_t destination_size) noexcept;

// MeshOptimizer vertex/index codec versions 0 and 1.
bool meshopt_decode_vertex(const std::uint8_t* source, std::size_t source_size,
                           std::uint32_t vertex_count, std::uint32_t vertex_size,
                           std::uint8_t* destination,
                           std::size_t destination_size) noexcept;
bool meshopt_decode_index(const std::uint8_t* source, std::size_t source_size,
                          std::uint32_t index_count, std::uint32_t index_size,
                          std::uint32_t* destination,
                          std::size_t destination_count) noexcept;

}  // namespace detail
}  // namespace dolly::vmdl

#if defined(_WIN32)
#define DOLLY_VMDL_THUMB_EXPORT extern "C" __declspec(dllexport)
#else
#define DOLLY_VMDL_THUMB_EXPORT extern "C"
#endif

// C ABI used by ``DollyNative.dll`` and ctypes in ``dolly/vpk_thumbnails.py``.
DOLLY_VMDL_THUMB_EXPORT int dolly_render_vmdl_thumbnail(
    const std::uint8_t* vmdl_data, std::size_t vmdl_size, std::uint32_t width,
    std::uint32_t height, std::uint8_t* out_rgba) noexcept;

DOLLY_VMDL_THUMB_EXPORT int dolly_extract_vmdl_materials(
    const std::uint8_t* vmdl_data, std::size_t vmdl_size,
    char* out_buf, std::size_t out_cap) noexcept;

DOLLY_VMDL_THUMB_EXPORT int dolly_extract_vmat_color(
    const std::uint8_t* vmat_data, std::size_t vmat_size,
    char* out_path, std::size_t out_cap, float* out_tint_rgb3) noexcept;

DOLLY_VMDL_THUMB_EXPORT int dolly_decode_vtex_mip(
    const std::uint8_t* vtex_data, std::size_t vtex_size,
    std::uint32_t max_dim, std::uint32_t* out_width, std::uint32_t* out_height,
    std::uint8_t* out_rgba, std::size_t out_cap) noexcept;

DOLLY_VMDL_THUMB_EXPORT int dolly_render_vmdl_thumbnail_textured(
    const std::uint8_t* vmdl_data, std::size_t vmdl_size,
    const dolly::vmdl::MaterialTexture* textures, std::size_t texture_count,
    std::uint32_t width, std::uint32_t height, std::uint8_t* out_rgba) noexcept;

DOLLY_VMDL_THUMB_EXPORT int dolly_render_vtex_card(
    const std::uint8_t* vtex_data, std::size_t vtex_size,
    std::uint32_t width, std::uint32_t height, std::uint8_t* out_rgba) noexcept;
