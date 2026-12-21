#pragma once
#include <algorithm>
#include <cstdint>

namespace dolly::depth {

// Active rendered sub-rectangle inside a scene depth texture (in texture pixels).
// Handles full-target draws (vp == tex) and Case 1 render-scale / FSR / DLSS
// sub-rects (vp_w < tex_w || vp_h < tex_h) with a 0.5-texel inward clamp so
// consumers never bleed across the sub-rect edge into unrendered margin texels.
struct DepthViewportRect {
    std::uint32_t tex_w = 0, tex_h = 0;
    std::uint32_t vp_x = 0, vp_y = 0;
    std::uint32_t vp_w = 0, vp_h = 0;

    static constexpr DepthViewportRect full(std::uint32_t w, std::uint32_t h) noexcept {
        return {w, h, 0, 0, w, h};
    }

    constexpr bool valid() const noexcept {
        return tex_w > 0 && tex_h > 0 && vp_w > 0 && vp_h > 0 && vp_x <= tex_w &&
               vp_y <= tex_h && vp_w <= tex_w - vp_x && vp_h <= tex_h - vp_y;
    }

    constexpr bool is_subrect() const noexcept {
        return valid() && (vp_x != 0 || vp_y != 0 || vp_w != tex_w || vp_h != tex_h);
    }

    constexpr bool operator==(const DepthViewportRect& other) const noexcept {
        return tex_w == other.tex_w && tex_h == other.tex_h && vp_x == other.vp_x &&
               vp_y == other.vp_y && vp_w == other.vp_w && vp_h == other.vp_h;
    }

    constexpr bool operator!=(const DepthViewportRect& other) const noexcept {
        return !(*this == other);
    }

    // Maps normalized screen UV [0, 1] into an integer texture pixel coordinate
    // strictly inside [vp_x, vp_x + vp_w - 1] x [vp_y, vp_y + vp_h - 1] with a
    // 0.5-texel inward clamp.
    void sample_texel(double u, double v, std::uint32_t& out_x,
                      std::uint32_t& out_y) const noexcept {
        if (!valid()) {
            out_x = out_y = 0;
            return;
        }
        const double half_u = 0.5 / double(vp_w);
        const double half_v = 0.5 / double(vp_h);
        const double cu = (std::clamp)(u, half_u, 1.0 - half_u);
        const double cv = (std::clamp)(v, half_v, 1.0 - half_v);
        const std::uint32_t lx =
            (std::min)(vp_w - 1, static_cast<std::uint32_t>(cu * double(vp_w)));
        const std::uint32_t ly =
            (std::min)(vp_h - 1, static_cast<std::uint32_t>(cv * double(vp_h)));
        out_x = vp_x + lx;
        out_y = vp_y + ly;
    }

    // Maps normalized screen UV [0, 1] into texture UV inside the active sub-rect
    // clamped inward by 0.5 texels so bilinear samplers never read margin texels.
    void sample_uv(double u, double v, double& out_u, double& out_v) const noexcept {
        if (!valid()) {
            out_u = out_v = 0.0;
            return;
        }
        const double half_u = 0.5 / double(tex_w);
        const double half_v = 0.5 / double(tex_h);
        const double lo_u = double(vp_x) / double(tex_w) + half_u;
        const double hi_u = (std::max)(lo_u, double(vp_x + vp_w) / double(tex_w) - half_u);
        const double lo_v = double(vp_y) / double(tex_h) + half_v;
        const double hi_v = (std::max)(lo_v, double(vp_y + vp_h) / double(tex_h) - half_v);
        const double raw_u =
            (double(vp_x) + (std::clamp)(u, 0.0, 1.0) * double(vp_w)) / double(tex_w);
        const double raw_v =
            (double(vp_y) + (std::clamp)(v, 0.0, 1.0) * double(vp_h)) / double(tex_h);
        out_u = (std::clamp)(raw_u, lo_u, hi_u);
        out_v = (std::clamp)(raw_v, lo_v, hi_v);
    }
};

}
