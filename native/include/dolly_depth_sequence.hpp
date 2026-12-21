#pragma once
#include "dolly_depth_readback.hpp"
#include <memory>

namespace dolly::depth {
class Sequence {
public:
    Sequence();
    ~Sequence();
    Sequence(const Sequence&) = delete;
    Sequence& operator=(const Sequence&) = delete;
    bool begin(const wchar_t* directory, bool write_exr, bool write_mov,
               std::uint32_t color_width = 0, std::uint32_t color_height = 0) noexcept;
    bool write(const RawFrame& frame, std::uint64_t capture_pts_100ns) noexcept;
    bool finish(std::uint64_t encoded_color_frames) noexcept;
    void discard() noexcept;
    long error() const noexcept;
    std::uint64_t count() const noexcept;
    const float* linear_data() const noexcept;
    std::size_t linear_count() const noexcept;
    bool exr() const noexcept;
    bool mov() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
