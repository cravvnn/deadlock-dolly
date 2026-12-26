#include "dolly_optical_sampler.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace optical_sampler {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kMmPerSourceUnit = 25.4;

// Standard Joe-Kuo Sobol direction numbers for dimensions 0, 1, 2 (32-bit MSB aligned).
std::uint32_t reverse_bits32(std::uint32_t v) noexcept {
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
    v = ((v >> 8) & 0x00FF00FFu) | ((v & 0x00FF00FFu) << 8);
    return (v >> 16) | (v << 16);
}

std::uint32_t sobol_raw(std::uint32_t index, std::uint32_t dim) noexcept {
    if (dim == 0u)
        return reverse_bits32(index);
    if (dim == 1u) {
        // Primitive polynomial x + 1 -> v[i] = v[i-1] ^ (v[i-1] >> 1), starting from 1<<31.
        std::uint32_t x = 0u;
        std::uint32_t v = 0x80000000u;
        for (std::uint32_t n = index; n != 0u; n >>= 1u) {
            if (n & 1u)
                x ^= v;
            v ^= (v >> 1u);
        }
        return x;
    }
    // Dim 2: primitive polynomial x^2 + x + 1 (degree 2, m = {1, 3}).
    static constexpr std::uint32_t kDir2[32] = {
        0x80000000u, 0xC0000000u, 0xA0000000u, 0xF0000000u, 0x88000000u, 0xCC000000u, 0xAA000000u,
        0xFF000000u, 0x80800000u, 0xC0C00000u, 0xA0A00000u, 0xF0F00000u, 0x88880000u, 0xCCCC0000u,
        0xAAAA0000u, 0xFFFF0000u, 0x80008000u, 0xC000C000u, 0xA000A000u, 0xF000F000u, 0x88008800u,
        0xCC00CC00u, 0xAA00AA00u, 0xFF00FF00u, 0x80808080u, 0xC0C0C0C0u, 0xA0A0A0A0u, 0xF0F0F0F0u,
        0x88888888u, 0xCCCCCCCCu, 0xAAAAAAAAu, 0xFFFFFFFFu,
    };
    std::uint32_t x = 0u;
    for (std::uint32_t bit = 0u; index != 0u && bit < 32u; ++bit, index >>= 1u) {
        if (index & 1u)
            x ^= kDir2[bit];
    }
    return x;
}

float load_f32(const unsigned char* p, std::size_t offset) noexcept {
    float v = 0.0f;
    std::memcpy(&v, p + offset, sizeof(v));
    return v;
}

void store_f32(unsigned char* p, std::size_t offset, float v) noexcept {
    std::memcpy(p + offset, &v, sizeof(v));
}

bool near_d(double a, double b, double tol = 1e-3) noexcept {
    return std::isfinite(a) && std::isfinite(b) &&
           std::abs(a - b) <= tol * std::max({1.0, std::abs(a), std::abs(b)});
}

void mul_p_transpose_v(const double p[16], const double v[16], double out[16]) noexcept {
    // Verified against native/shaders/dolly_weather_view.hlsl:99: viewProj = mul(P, transpose(V)).
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k)
                s += p[r * 4 + k] * v[c * 4 + k];
            out[r * 4 + c] = s;
        }
    }
}

bool invert_4x4_d(const double m[16], double out[16]) noexcept {
    double a[4][8]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = m[r * 4 + c];
            a[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int piv = col;
        for (int r = col + 1; r < 4; ++r)
            if (std::abs(a[r][col]) > std::abs(a[piv][col]))
                piv = r;
        if (std::abs(a[piv][col]) < 1e-12)
            return false;
        if (piv != col)
            for (int c = 0; c < 8; ++c)
                std::swap(a[piv][c], a[col][c]);
        const double diag = a[col][col];
        for (int c = 0; c < 8; ++c)
            a[col][c] /= diag;
        for (int r = 0; r < 4; ++r) {
            if (r == col)
                continue;
            const double f = a[r][col];
            for (int c = 0; c < 8; ++c)
                a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = a[r][c + 4];
    return true;
}

bool matrices_close(const double a[16], const double b[16], double tol) noexcept {
    for (int i = 0; i < 16; ++i)
        if (!near_d(a[i], b[i], tol))
            return false;
    return true;
}

bool matrices_close_transpose(const double a[16], const double b[16], double tol) noexcept {
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            if (!near_d(a[r * 4 + c], b[c * 4 + r], tol))
                return false;
    return true;
}

std::mutex gStateMutex;
optical_still_wire::Config gConfig{};
ActiveFrameParams gFrameParams{};
std::atomic<bool> gCbvArmed{false};
std::atomic<bool> gOffAxisActive{false};
std::atomic<std::uint64_t> gPatchedCount{0};

struct ShadowEntry {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Resource* res = nullptr;
    unsigned sub = 0;
    void* gpu_ptr = nullptr;
    std::size_t bytes = 0;
    std::vector<unsigned char> shadow;
    bool in_use = false;
};

std::mutex gShadowMutex;
std::array<ShadowEntry, 16> gShadows{};

}  // namespace

float halton(std::uint32_t index, std::uint32_t base) noexcept {
    if (base < 2u)
        return 0.0f;
    double f = 1.0;
    double r = 0.0;
    std::uint32_t i = index;
    while (i > 0u) {
        f /= double(base);
        r += f * double(i % base);
        i /= base;
    }
    return static_cast<float>(r);
}

std::uint32_t owen_scramble_u32(std::uint32_t x, std::uint32_t seed) noexcept {
    // Laine-Karras fast Owen permutation in reversed bit space.
    x = reverse_bits32(x);
    x += seed;
    x ^= x * 0x6C50B47Cu;
    x ^= x * 0xB82F1E52u;
    x ^= x * 0xC7AFE638u;
    x ^= x * 0x8D22F6E6u;
    return reverse_bits32(x);
}

float sobol_owen(std::uint32_t index, std::uint32_t dim, std::uint32_t seed) noexcept {
    const std::uint32_t raw = sobol_raw(index, dim);
    const std::uint32_t scrambled = owen_scramble_u32(raw, seed ^ (dim * 0x9E3779B9u + 0xA511E9B3u));
    return static_cast<float>(double(scrambled) * (1.0 / 4294967296.0));
}

void concentric_polygon_disk(float u1, float u2, std::uint32_t blades, float rotation_deg,
                             float anamorphic_squeeze, float& out_u, float& out_v) noexcept {
    // Shirley-Chiu concentric square-to-disk mapping, warped onto an N-gon iris
    // when blades >= 5, rotated by blade_rotation_deg, and squeezed horizontally.
    const double sx = 2.0 * double(std::clamp(u1, 0.0f, 1.0f)) - 1.0;
    const double sy = 2.0 * double(std::clamp(u2, 0.0f, 1.0f)) - 1.0;
    if (std::abs(sx) < 1e-12 && std::abs(sy) < 1e-12) {
        out_u = 0.0f;
        out_v = 0.0f;
        return;
    }
    double r = 0.0;
    double theta = 0.0;
    if (std::abs(sx) > std::abs(sy)) {
        r = sx;
        theta = (kPi / 4.0) * (sy / sx);
    } else {
        r = sy;
        theta = (kPi / 2.0) - (kPi / 4.0) * (sx / sy);
    }
    if (r < 0.0) {
        r = -r;
        theta += kPi;
    }
    if (blades >= 5u && blades <= 12u) {
        const double n = double(blades);
        const double sector = 2.0 * kPi / n;
        const double half = sector * 0.5;
        double a = std::fmod(theta, sector);
        if (a < 0.0)
            a += sector;
        a -= half;
        const double poly_r = std::cos(half) / std::max(std::cos(a), 0.25);
        r *= poly_r;
    }
    theta += double(rotation_deg) * kDegToRad;
    const double sq = std::clamp(double(anamorphic_squeeze), 0.5, 2.0);
    out_u = static_cast<float>((r * std::cos(theta)) / sq);
    out_v = static_cast<float>(r * std::sin(theta));
}

Sample3D evaluate_sample(const optical_still_wire::Config& cfg, std::uint32_t sample_idx) noexcept {
    Sample3D out{};
    const std::uint32_t n = std::max<std::uint32_t>(1u, cfg.optical_samples);
    const std::uint32_t k = sample_idx % n;
    const bool sharp = (cfg.sharp_index < n) && (k == cfg.sharp_index);
    out.is_sharp = sharp;
    out.t = (float(k) + 0.5f) / float(n);

    if (cfg.use_manual_uv) {
        out.u = sharp ? 0.0f : cfg.manual_aperture_uv[0];
        out.v = sharp ? 0.0f : cfg.manual_aperture_uv[1];
        out.jx = sharp ? 0.0f : cfg.jitter_px[0];
        out.jy = sharp ? 0.0f : cfg.jitter_px[1];
        return out;
    }

    if (sharp) {
        out.u = 0.0f;
        out.v = 0.0f;
        out.jx = 0.0f;
        out.jy = 0.0f;
        return out;
    }

    if (cfg.optical_dof()) {
        const float u1 = sobol_owen(k + 1u, 1u, cfg.sobol_seed);
        const float u2 = sobol_owen(k + 1u, 2u, cfg.sobol_seed);
        concentric_polygon_disk(u1, u2, cfg.blades, cfg.blade_rotation_deg,
                                cfg.anamorphic_squeeze, out.u, out.v);
        // Stratified temporal jitter within bin k when running joint video DOF x shutter.
        if (cfg.mode == optical_still_wire::kModeVideoJointDof) {
            const float jt = sobol_owen(k + 1u, 0u, cfg.sobol_seed);
            out.t = (float(k) + jt) / float(n);
        }
    }

    if (cfg.ssaa_halton()) {
        const std::uint32_t h_idx = (k % std::max<std::uint32_t>(1u, cfg.ssaa_samples)) + 1u;
        out.jx = halton(h_idx, 2u) - 0.5f;
        out.jy = halton(h_idx, 3u) - 0.5f;
    }
    return out;
}

float world_aperture_radius(float focal_length_mm, float fstop, float world_scale) noexcept {
    const double f = std::clamp(double(focal_length_mm), 14.0, 200.0);
    const double n = std::clamp(double(fstop), 1.2, 22.0);
    const double sc = std::clamp(double(world_scale), 0.0, 8.0);
    return static_cast<float>((f / (2.0 * n * kMmPerSourceUnit)) * sc);
}

FrustumTransform compute_tile_frustum(float full_w, float full_h, float x0, float y0, float x1,
                                      float y1, float pad_l, float pad_r, float pad_t,
                                      float pad_b) noexcept {
    FrustumTransform ft{};
    if (!(full_w > 0.0f) || !(full_h > 0.0f))
        return ft;
    const double l = 2.0 * double(x0 - pad_l) / double(full_w) - 1.0;
    const double r = 2.0 * double(x1 + pad_r) / double(full_w) - 1.0;
    const double t = 1.0 - 2.0 * double(y0 - pad_t) / double(full_h);
    const double b = 1.0 - 2.0 * double(y1 + pad_b) / double(full_h);
    const double dx = r - l;
    const double dy = t - b;
    if (!(dx > 1e-6) || !(dy > 1e-6))
        return ft;
    ft.scale_x = static_cast<float>(2.0 / dx);
    ft.scale_y = static_cast<float>(2.0 / dy);
    ft.offset_x = static_cast<float>(-(r + l) / dx);
    ft.offset_y = static_cast<float>(-(t + b) / dy);
    return ft;
}

ActiveFrameParams build_frame_params(const optical_still_wire::Config& cfg,
                                     std::uint32_t sample_idx, float fov_x_deg,
                                     float aspect) noexcept {
    ActiveFrameParams p{};
    if (!cfg.active())
        return p;

    p.active = true;
    p.tiled = cfg.tiled();
    p.preserve_shear = cfg.preserve_shear() || cfg.tiled() || cfg.optical_dof() || cfg.ssaa_halton();
    p.suppress_post_dof = cfg.suppress_post_dof() || cfg.optical_dof();
    p.suppress_post_fx = cfg.suppress_post_fx() || cfg.tiled();
    p.freeze_weather = cfg.freeze_weather() || cfg.tiled() ||
                       (cfg.mode == optical_still_wire::kModeStillOpticalHdr);
    p.fov_overscan = cfg.fov_overscan;

    if (cfg.tiled()) {
        p.proj_scale_x = cfg.proj_scale[0];
        p.proj_scale_y = cfg.proj_scale[1];
        p.proj_offset_x = cfg.proj_offset[0];
        p.proj_offset_y = cfg.proj_offset[1];
        p.tile_origin_px[0] = cfg.tile_origin_px[0];
        p.tile_origin_px[1] = cfg.tile_origin_px[1];
        p.tile_size_px[0] = cfg.tile_size_px[0];
        p.tile_size_px[1] = cfg.tile_size_px[1];
        p.full_size_px[0] = cfg.full_size_px[0];
        p.full_size_px[1] = cfg.full_size_px[1];
    }

    const Sample3D s = evaluate_sample(cfg, sample_idx);
    p.is_sharp_subframe = s.is_sharp;
    p.jitter_px_x = cfg.use_manual_uv ? cfg.jitter_px[0] : s.jx;
    p.jitter_px_y = cfg.use_manual_uv ? cfg.jitter_px[1] : s.jy;

    if (cfg.optical_dof() && !s.is_sharp) {
        const double r_world =
            double(world_aperture_radius(cfg.focal_length_mm, cfg.aperture_fstop, cfg.world_scale));
        const double focus = std::max(10.0, double(cfg.focus_distance));
        const double fov_x = std::clamp(double(fov_x_deg > 1.0f ? fov_x_deg : 90.0f), 5.0, 170.0);
        const double asp = std::clamp(double(aspect > 0.1f ? aspect : 16.0f / 9.0f), 0.25, 4.0);
        const double tan_x = std::tan(0.5 * fov_x * kDegToRad);
        const double tan_y = tan_x / asp;
        const double dx = r_world * double(s.u);
        const double dy = r_world * double(s.v);
        p.origin_right_shift = static_cast<float>(dx);
        p.origin_up_shift = static_cast<float>(dy);
        p.focus_distance = static_cast<float>(focus);
        p.aperture_shear_x = static_cast<float>(dx / std::max(focus * tan_x, 1e-4));
        p.aperture_shear_y = static_cast<float>(dy / std::max(focus * tan_y, 1e-4));
    }
    return p;
}

bool patch_per_view_cbv(void* cbv_bytes, std::size_t size,
                        const ActiveFrameParams& params) noexcept {
    if (!cbv_bytes || size < 464u || !params.active)
        return false;
    const bool need_scale = (std::abs(params.proj_scale_x - 1.0f) > 1e-6f) ||
                            (std::abs(params.proj_scale_y - 1.0f) > 1e-6f);
    const bool need_offset = (std::abs(params.proj_offset_x) > 1e-6f) ||
                             (std::abs(params.proj_offset_y) > 1e-6f);
    const bool need_shear = (std::abs(params.aperture_shear_x) > 1e-7f) ||
                            (std::abs(params.aperture_shear_y) > 1e-7f) ||
                            (std::abs(params.jitter_px_x) > 1e-7f) ||
                            (std::abs(params.jitter_px_y) > 1e-7f);
    if (!need_scale && !need_offset && !need_shear)
        return false;

    auto* data = static_cast<unsigned char*>(cbv_bytes);
    const double vp_w = double(load_f32(data, 328));
    const double vp_h = double(load_f32(data, 332));
    const double inv_w = double(load_f32(data, 336));
    const double inv_h = double(load_f32(data, 340));
    if (!(vp_w >= 64.0 && vp_w <= 16384.0) || !(vp_h >= 64.0 && vp_h <= 16384.0) ||
        !near_d(inv_w * vp_w, 1.0, 1e-3) || !near_d(inv_h * vp_h, 1.0, 1e-3))
        return false;

    // Verify affine V (+128..191) and perspective P (+192..255) matching dolly_depth.cpp.
    if (!near_d(load_f32(data, 140), 0.0, 1e-4) || !near_d(load_f32(data, 156), 0.0, 1e-4) ||
        !near_d(load_f32(data, 172), 0.0, 1e-4) || !near_d(load_f32(data, 188), 1.0, 1e-4))
        return false;
    static constexpr unsigned kZeroP[8] = {1u, 3u, 4u, 7u, 8u, 9u, 12u, 13u};
    for (unsigned z : kZeroP)
        if (!near_d(load_f32(data, 192u + z * 4u), 0.0, 1e-4))
            return false;

    double V[16]{}, P[16]{};
    for (int i = 0; i < 16; ++i) {
        V[i] = double(load_f32(data, 128u + i * 4u));
        P[i] = double(load_f32(data, 192u + i * 4u));
        if (!std::isfinite(V[i]) || !std::isfinite(P[i]))
            return false;
    }
    const double p32 = P[14]; // P[3][2] at offset 248
    if (!(std::abs(p32) > 1e-6) || !(std::abs(P[0]) > 1e-6) || !(std::abs(P[5]) > 1e-6))
        return false;

    // Check V rotation orthogonality.
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            double d = 0.0;
            for (int k = 0; k < 3; ++k)
                d += V[k * 4 + i] * V[k * 4 + j];
            if (!near_d(d, i == j ? 1.0 : 0.0, 1e-2))
                return false;
        }
    }

    // Dynamic sign of P[3][2]: s_w = -1 for right-handed -Z forward (Source 2).
    const double s_w = (p32 < 0.0) ? -1.0 : 1.0;

    // Source 2 PerViewConstantBuffer_t stores g_matWorldToProjection at +0..63
    // in camera-relative column-major form: transpose(P * V_rot^T), where V_rot
    // is V with translation zeroed (vertex shaders subtract g_vCameraPositionWs
    // before multiplying). g_matProjectionToWorld at +64..127 is world-space
    // transpose(inv(P * V^T)). Match both camera-relative and full world-space
    // conventions in either row-major or column-major layout — fail-closed if
    // +0..63 does not match any verified layout so patched_cbvs never lies!
    double V_rot[16]{};
    std::memcpy(V_rot, V, sizeof(V_rot));
    V_rot[12] = 0.0;
    V_rot[13] = 0.0;
    V_rot[14] = 0.0;
    V_rot[15] = 1.0;

    double orig_vp_world[16]{}, orig_vp_camrel[16]{};
    double orig_inv_world[16]{}, orig_inv_camrel[16]{};
    mul_p_transpose_v(P, V, orig_vp_world);
    mul_p_transpose_v(P, V_rot, orig_vp_camrel);
    const bool have_orig_inv_world = invert_4x4_d(orig_vp_world, orig_inv_world);
    const bool have_orig_inv_camrel = invert_4x4_d(orig_vp_camrel, orig_inv_camrel);

    double slot0[16]{}, slot64[16]{};
    for (int i = 0; i < 16; ++i) {
        slot0[i] = double(load_f32(data, i * 4u));
        slot64[i] = double(load_f32(data, 64u + i * 4u));
    }

    enum class Slot0Layout { None, CamRelCM, CamRelRM, WorldRM, WorldCM };
    Slot0Layout s0_layout = Slot0Layout::None;
    if (matrices_close_transpose(slot0, orig_vp_camrel, 2e-3))
        s0_layout = Slot0Layout::CamRelCM;
    else if (matrices_close(slot0, orig_vp_camrel, 2e-3))
        s0_layout = Slot0Layout::CamRelRM;
    else if (matrices_close(slot0, orig_vp_world, 2e-3))
        s0_layout = Slot0Layout::WorldRM;
    else if (matrices_close_transpose(slot0, orig_vp_world, 2e-3))
        s0_layout = Slot0Layout::WorldCM;

    // Fail-closed: never report a patched CBV unless g_matWorldToProjection
    // at +0..63 actually verified and will be rewritten alongside P!
    if (s0_layout == Slot0Layout::None)
        return false;

    enum class Slot64Layout { None, WorldCM, WorldRM, CamRelCM, CamRelRM };
    Slot64Layout s64_layout = Slot64Layout::None;
    if (have_orig_inv_world && matrices_close_transpose(slot64, orig_inv_world, 2e-3))
        s64_layout = Slot64Layout::WorldCM;
    else if (have_orig_inv_world && matrices_close(slot64, orig_inv_world, 2e-3))
        s64_layout = Slot64Layout::WorldRM;
    else if (have_orig_inv_camrel && matrices_close_transpose(slot64, orig_inv_camrel, 2e-3))
        s64_layout = Slot64Layout::CamRelCM;
    else if (have_orig_inv_camrel && matrices_close(slot64, orig_inv_camrel, 2e-3))
        s64_layout = Slot64Layout::CamRelRM;

    // Apply off-axis tile transform T_tile * P and thin-lens / Halton sub-pixel shear.
    // Note: T_tile scales row 0 by S_x and adds O_x * row 3 (whose only non-zero entry is P[3][2] = p32!).
    // When optical DOF origin shift + focus_distance are active, compute exact
    // shear directly from live P[0][0] & P[1][1] so the focal plane stays locked
    // to 0.000 px regardless of Source 2's FOV/aspect scaling convention!
    double P2[16]{};
    std::memcpy(P2, P, sizeof(P2));
    const double sx = double(params.proj_scale_x);
    const double sy = double(params.proj_scale_y);
    const double ox = double(params.proj_offset_x);
    const double oy = double(params.proj_offset_y);
    const double dx_jit = 2.0 * double(params.jitter_px_x) / vp_w;
    const double dy_jit = -2.0 * double(params.jitter_px_y) / vp_h;
    const bool use_exact_focus_shear =
        params.focus_distance > 1e-3f &&
        (std::abs(params.origin_right_shift) > 1e-7f || std::abs(params.origin_up_shift) > 1e-7f);
    const double eff_shear_x = use_exact_focus_shear
                                   ? (P[0] * double(params.origin_right_shift) /
                                      double(params.focus_distance))
                                   : double(params.aperture_shear_x);
    const double eff_shear_y = use_exact_focus_shear
                                   ? (P[5] * double(params.origin_up_shift) /
                                      double(params.focus_distance))
                                   : double(params.aperture_shear_y);

    P2[0] = P[0] * sx;
    P2[5] = P[5] * sy;
    P2[2] = P[2] * sx + p32 * ox + s_w * (sx * eff_shear_x + dx_jit);
    P2[6] = P[6] * sy + p32 * oy + s_w * (sy * eff_shear_y + dy_jit);

    double new_vp_world[16]{}, new_vp_camrel[16]{};
    double new_inv_world[16]{}, new_inv_camrel[16]{};
    mul_p_transpose_v(P2, V, new_vp_world);
    mul_p_transpose_v(P2, V_rot, new_vp_camrel);
    const bool have_new_inv_world =
        (s64_layout == Slot64Layout::WorldCM || s64_layout == Slot64Layout::WorldRM) &&
        invert_4x4_d(new_vp_world, new_inv_world);
    const bool have_new_inv_camrel =
        (s64_layout == Slot64Layout::CamRelCM || s64_layout == Slot64Layout::CamRelRM) &&
        invert_4x4_d(new_vp_camrel, new_inv_camrel);
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(P2[i]) || !std::isfinite(new_vp_world[i]) ||
            !std::isfinite(new_vp_camrel[i]))
            return false;
    }

    auto write_rm = [&](std::size_t base_off, const double m[16]) noexcept {
        for (int i = 0; i < 16; ++i)
            store_f32(data, base_off + i * 4u, static_cast<float>(m[i]));
    };
    auto write_cm = [&](std::size_t base_off, const double m[16]) noexcept {
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                store_f32(data, base_off + (r * 4 + c) * 4u, static_cast<float>(m[c * 4 + r]));
    };

    // Write patched P (+192..255).
    store_f32(data, 192u + 0u * 4u, static_cast<float>(P2[0]));
    store_f32(data, 192u + 2u * 4u, static_cast<float>(P2[2]));
    store_f32(data, 192u + 5u * 4u, static_cast<float>(P2[5]));
    store_f32(data, 192u + 6u * 4u, static_cast<float>(P2[6]));

    // Write recomputed g_matWorldToProjection (+0..63).
    switch (s0_layout) {
    case Slot0Layout::CamRelCM: write_cm(0u, new_vp_camrel); break;
    case Slot0Layout::CamRelRM: write_rm(0u, new_vp_camrel); break;
    case Slot0Layout::WorldRM: write_rm(0u, new_vp_world); break;
    case Slot0Layout::WorldCM: write_cm(0u, new_vp_world); break;
    case Slot0Layout::None: break;
    }

    // Write recomputed g_matProjectionToWorld (+64..127) if verified present.
    if (s64_layout == Slot64Layout::WorldCM && have_new_inv_world)
        write_cm(64u, new_inv_world);
    else if (s64_layout == Slot64Layout::WorldRM && have_new_inv_world)
        write_rm(64u, new_inv_world);
    else if (s64_layout == Slot64Layout::CamRelCM && have_new_inv_camrel)
        write_cm(64u, new_inv_camrel);
    else if (s64_layout == Slot64Layout::CamRelRM && have_new_inv_camrel)
        write_rm(64u, new_inv_camrel);

    gPatchedCount.fetch_add(1u, std::memory_order_relaxed);
    return true;
}

void publish_config(const optical_still_wire::Config& cfg) noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gConfig = cfg;
    gFrameParams = build_frame_params(cfg, cfg.sample_index, 90.0f, 16.0f / 9.0f);
    gCbvArmed.store(gFrameParams.active, std::memory_order_release);
    gOffAxisActive.store(gFrameParams.active && gFrameParams.preserve_shear,
                         std::memory_order_release);
}

void clear_config() noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gConfig = optical_still_wire::Config{};
    gFrameParams = ActiveFrameParams{};
    gCbvArmed.store(false, std::memory_order_release);
    gOffAxisActive.store(false, std::memory_order_release);
}

optical_still_wire::Config current_config() noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    return gConfig;
}

void set_runtime_sample(std::uint32_t sample_idx, float fov_x_deg, float aspect) noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    if (!gConfig.active()) {
        gFrameParams = ActiveFrameParams{};
        gCbvArmed.store(false, std::memory_order_release);
        gOffAxisActive.store(false, std::memory_order_release);
        return;
    }
    gFrameParams = build_frame_params(gConfig, sample_idx, fov_x_deg, aspect);
    gCbvArmed.store(gFrameParams.active, std::memory_order_release);
    gOffAxisActive.store(gFrameParams.active && gFrameParams.preserve_shear,
                         std::memory_order_release);
}

ActiveFrameParams active_frame_params() noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    return gFrameParams;
}

bool cbv_patch_armed() noexcept {
    return gCbvArmed.load(std::memory_order_acquire);
}

bool off_axis_shear_active() noexcept {
    return gOffAxisActive.load(std::memory_order_acquire);
}

void tile_global_info(float out_xywh[4]) noexcept {
    if (!out_xywh)
        return;
    std::lock_guard<std::mutex> lock(gStateMutex);
    if (gFrameParams.tiled && gFrameParams.full_size_px[0] > 0.0f &&
        gFrameParams.full_size_px[1] > 0.0f) {
        out_xywh[0] = gFrameParams.tile_origin_px[0];
        out_xywh[1] = gFrameParams.tile_origin_px[1];
        out_xywh[2] = gFrameParams.full_size_px[0];
        out_xywh[3] = gFrameParams.full_size_px[1];
    } else {
        out_xywh[0] = 0.0f;
        out_xywh[1] = 0.0f;
        out_xywh[2] = 0.0f;
        out_xywh[3] = 0.0f;
    }
}

void* on_map_discard(ID3D11DeviceContext* ctx, ID3D11Resource* res, unsigned sub,
                     void* gpu_ptr, std::size_t byte_width) noexcept {
    if (!gCbvArmed.load(std::memory_order_acquire) || !ctx || !res || !gpu_ptr || sub != 0u ||
        byte_width < 464u || byte_width > 4u * 1024u * 1024u)
        return gpu_ptr;
    try {
        std::lock_guard<std::mutex> lock(gShadowMutex);
        for (auto& slot : gShadows) {
            if (!slot.in_use) {
                slot.ctx = ctx;
                slot.res = res;
                slot.sub = sub;
                slot.gpu_ptr = gpu_ptr;
                slot.bytes = byte_width;
                if (slot.shadow.size() < byte_width)
                    slot.shadow.resize(byte_width);
                // Zero shadow slice before handing to the caller so stale prior
                // CBV bytes are never re-scanned or copied into GPU memory.
                std::memset(slot.shadow.data(), 0, byte_width);
                slot.in_use = true;
                return slot.shadow.data();
            }
        }
    } catch (...) {
    }
    return gpu_ptr;
}

void on_unmap(ID3D11DeviceContext* ctx, ID3D11Resource* res, unsigned sub) noexcept {
    if (!ctx || !res || sub != 0u)
        return;
    ShadowEntry* found = nullptr;
    {
        std::lock_guard<std::mutex> lock(gShadowMutex);
        for (auto& slot : gShadows) {
            if (slot.in_use && slot.ctx == ctx && slot.res == res && slot.sub == sub) {
                found = &slot;
                break;
            }
        }
        if (!found)
            return;
        if (gCbvArmed.load(std::memory_order_acquire)) {
            const ActiveFrameParams params = active_frame_params();
            // DX11.1 VSSetConstantBuffers1 aligns CBV slices to 256-byte boundaries.
            for (std::size_t off = 0; off + 464u <= found->bytes; off += 256u) {
                patch_per_view_cbv(found->shadow.data() + off, found->bytes - off, params);
            }
        }
        std::memcpy(found->gpu_ptr, found->shadow.data(), found->bytes);
        found->in_use = false;
        found->ctx = nullptr;
        found->res = nullptr;
        found->gpu_ptr = nullptr;
        found->bytes = 0;
    }
}

const void* on_update_subresource(ID3D11Resource* res, const void* src,
                                  std::size_t byte_width, void* scratch,
                                  std::size_t scratch_bytes) noexcept {
    if (!gCbvArmed.load(std::memory_order_acquire) || !res || !src || !scratch ||
        byte_width < 464u || byte_width > scratch_bytes)
        return src;
    std::memcpy(scratch, src, byte_width);
    const ActiveFrameParams params = active_frame_params();
    bool patched = false;
    auto* bytes = static_cast<unsigned char*>(scratch);
    for (std::size_t off = 0; off + 464u <= byte_width; off += 256u) {
        if (patch_per_view_cbv(bytes + off, byte_width - off, params))
            patched = true;
    }
    if (patched)
        return scratch;
    return src;
}

std::uint64_t patched_cbv_count() noexcept {
    return gPatchedCount.load(std::memory_order_relaxed);
}

void reset_stats() noexcept {
    gPatchedCount.store(0u, std::memory_order_relaxed);
}

}  // namespace optical_sampler
