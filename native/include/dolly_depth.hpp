#pragma once
#include "dolly_depth_viewport.hpp"
#include "dolly_exr_writer.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace dolly::depth {
// The inverse projection's lower-right 2x2, as supplied by the scene's
// PerViewConstantBuffer_t. It must be sampled with the depth, never guessed
// from FOV or a different frame's camera status.
struct Projection {
    std::array<double, 4> inverse_z{};
    double viewport_min = 0, viewport_max = 1;
    std::array<double, 16> view_matrix{};
    std::array<double, 16> projection_matrix{};
    std::array<double, 3> position{}, up{}, forward{};
    double near_clip = 0, far_clip = 0;
    bool view_valid = false;
    bool valid() const noexcept;
    bool linearize(double device_z, float& distance) const noexcept;
};

enum class Format { d24s8, d32_float };
bool read_per_view_projection(const void* bytes, std::size_t size,
                              const DepthViewportRect& viewport, Projection& output) noexcept;
bool read_per_view_projection(const void* bytes, std::size_t size, std::uint32_t width,
                              std::uint32_t height, Projection& output) noexcept;
bool convert(const void* source, std::size_t source_bytes, std::size_t row_pitch,
             std::uint32_t width, std::uint32_t height, Format format, const Projection& projection,
             float* destination, std::size_t destination_count) noexcept;
bool preview(const float* source, std::size_t count, double near_distance, double far_distance,
             std::uint8_t* destination) noexcept;

struct Frame {
    std::uint32_t width = 0, height = 0;
    std::uint64_t sample = 0;
    double replay_time = 0;
    Projection projection;
    std::uint64_t capture_pts_100ns = 0;
    DepthViewportRect viewport{};
    DepthViewportRect calibration_viewport{};
};
// Lossless ZIP16-compressed single-part scanline OpenEXR, one 32-bit FLOAT Z
// channel, written atomically via OpenEXRCore + libdeflate. Call only on an
// output worker; fails without overwriting when allow_overwrite is false.
bool write_exr(const std::string& utf8_path, const Frame& frame, const float* pixels,
               std::size_t count, bool allow_overwrite = false,
               exr::Compression compression = exr::Compression::Zip);
}
