#pragma once

#include <cstddef>
#include <cstdint>

namespace dolly::vmdl {

struct RenderStats {
    std::uint32_t vertices = 0;
    std::uint32_t triangles = 0;
    std::uint32_t drawn_triangles = 0;
    bool meshopt = false;
    bool textured = false;
};

struct MaterialTexture {
    const char* material = nullptr;
    const std::uint8_t* rgba = nullptr;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    float tint[3] = {1.0f, 1.0f, 1.0f};
};

bool render_thumbnail(const std::uint8_t* data, std::size_t size,
                      std::uint32_t width, std::uint32_t height,
                      std::uint8_t* out_rgba,
                      RenderStats* stats = nullptr) noexcept;

bool render_thumbnail_textured(const std::uint8_t* data, std::size_t size,
                               const MaterialTexture* textures,
                               std::size_t texture_count,
                               std::uint32_t width, std::uint32_t height,
                               std::uint8_t* out_rgba,
                               RenderStats* stats = nullptr) noexcept;

std::size_t extract_vmdl_materials(const std::uint8_t* data, std::size_t size,
                                   char* out_buf, std::size_t out_cap) noexcept;

bool extract_vmat_color(const std::uint8_t* vmat_data, std::size_t vmat_size,
                        char* out_path, std::size_t out_cap,
                        float out_tint[3]) noexcept;

namespace detail {

bool lz4_block_decompress(const std::uint8_t* source, std::size_t source_size,
                          std::uint8_t* destination,
                          std::size_t destination_size) noexcept;

bool meshopt_decode_vertex(const std::uint8_t* source, std::size_t source_size,
                           std::uint32_t vertex_count, std::uint32_t vertex_size,
                           std::uint8_t* destination,
                           std::size_t destination_size) noexcept;
bool meshopt_decode_index(const std::uint8_t* source, std::size_t source_size,
                          std::uint32_t index_count, std::uint32_t index_size,
                          std::uint32_t* destination,
                          std::size_t destination_count) noexcept;

}
}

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
