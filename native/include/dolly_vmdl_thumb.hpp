#pragma once

#include <cstddef>
#include <cstdint>

// Self-contained Source 2 ``.vmdl_c`` thumbnail renderer: resource block
// reader, binary KV3, LZ4 and MeshOptimizer decoders and a small shaded
// software rasterizer. No third-party library, no Direct3D and no game module
// is touched; every read is bounded against the supplied buffer.
namespace dolly::vmdl {

struct RenderStats {
    std::uint32_t vertices = 0;
    std::uint32_t triangles = 0;
    std::uint32_t drawn_triangles = 0;
    bool meshopt = false;
};

// Renders a lit RGBA thumbnail (``width * height * 4`` bytes, top-down).
// Returns true when a mesh was decoded and drawn. Never throws.
bool render_thumbnail(const std::uint8_t* data, std::size_t size,
                      std::uint32_t width, std::uint32_t height,
                      std::uint8_t* out_rgba,
                      RenderStats* stats = nullptr) noexcept;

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
