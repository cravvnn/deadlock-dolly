#include "dolly_curve_sculpt.hpp"
#include "dolly_anim_layers.hpp"

#include <algorithm>
#include <cmath>

namespace dolly::curve_sculpt {
namespace {

constexpr float kPi = 3.14159265358979323846f;

float clamp01(float v) noexcept {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

float shape_ramp(float u, FalloffKind kind) noexcept {
    u = clamp01(u);
    switch (kind) {
    case FalloffKind::Linear:
        return u;
    case FalloffKind::EaseIn:
        return u * u;
    case FalloffKind::EaseOut:
        return 1.0f - (1.0f - u) * (1.0f - u);
    case FalloffKind::Bell:
        return 0.5f - 0.5f * std::cos(kPi * u);
    case FalloffKind::Smoothstep:
    default:
        return u * u * (3.0f - 2.0f * u);
    }
}

rig::Quat normalize_q(const rig::Quat& q) noexcept {
    const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(len > 1e-12f))
        return rig::Quat{0.0f, 0.0f, 0.0f, 1.0f};
    return rig::Quat{q.x / len, q.y / len, q.z / len, q.w / len};
}

rig::Quat quat_conj(const rig::Quat& q) noexcept {
    return rig::Quat{-q.x, -q.y, -q.z, q.w};
}

// Tangent-space log map: unit quaternion -> rotation vector (axis * angle).
std::array<float, 3> quat_log(const rig::Quat& q_in) noexcept {
    rig::Quat q = normalize_q(q_in);
    if (q.w < 0.0f)
        q = rig::Quat{-q.x, -q.y, -q.z, -q.w};
    const float sin_half = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    if (sin_half < 1e-6f)
        return {2.0f * q.x, 2.0f * q.y, 2.0f * q.z};
    const float half_angle = std::atan2(sin_half, q.w);
    const float scale = (2.0f * half_angle) / sin_half;
    return {q.x * scale, q.y * scale, q.z * scale};
}

// Tangent-space exp map: rotation vector (axis * angle) -> unit quaternion.
rig::Quat quat_exp(const std::array<float, 3>& v) noexcept {
    const float angle = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (angle < 1e-6f)
        return normalize_q(rig::Quat{0.5f * v[0], 0.5f * v[1], 0.5f * v[2], 1.0f});
    const float half = 0.5f * angle;
    const float s = std::sin(half) / angle;
    return normalize_q(rig::Quat{v[0] * s, v[1] * s, v[2] * s, std::cos(half)});
}

// Deterministic pseudo-random signed float in [-1, 1] from index + seed.
float det_noise(std::uint32_t idx, std::uint32_t axis, std::uint32_t seed) noexcept {
    std::uint32_t x = idx * 747796405u + axis * 2891336453u + seed * 277803737u + 1u;
    x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    x = (x >> 22u) ^ x;
    return (float(x & 0xFFFFu) / 32767.5f) - 1.0f;
}

// Geodesic Fréchet mean of weighted unit quaternions via 4 Riemannian Gauss-Newton steps.
rig::Quat frechet_mean(const std::vector<rig::Quat>& qs, const std::vector<float>& ws) noexcept {
    if (qs.empty())
        return rig::Quat{0, 0, 0, 1};
    rig::Quat mean = normalize_q(qs[qs.size() / 2]);
    float w_sum = 0.0f;
    for (float w : ws)
        w_sum += w;
    if (!(w_sum > 1e-8f))
        return mean;
    for (int iter = 0; iter < 4; ++iter) {
        std::array<float, 3> tangent{0.0f, 0.0f, 0.0f};
        const rig::Quat inv_mean = quat_conj(mean);
        for (std::size_t i = 0; i < qs.size(); ++i) {
            const auto v = quat_log(anim_layers::quat_mul(inv_mean, qs[i]));
            const float w = ws[i] / w_sum;
            tangent[0] += v[0] * w;
            tangent[1] += v[1] * w;
            tangent[2] += v[2] * w;
        }
        mean = anim_layers::quat_mul(mean, quat_exp(tangent));
        if (tangent[0] * tangent[0] + tangent[1] * tangent[1] + tangent[2] * tangent[2] < 1e-10f)
            break;
    }
    return mean;
}

rig::Quat sample_quat_at(const std::vector<QuatSample>& samples, double t) noexcept {
    if (samples.empty())
        return rig::Quat{0, 0, 0, 1};
    if (t <= samples.front().time)
        return samples.front().q;
    if (t >= samples.back().time)
        return samples.back().q;
    for (std::size_t i = 0; i + 1 < samples.size(); ++i) {
        if (t >= samples[i].time && t <= samples[i + 1].time) {
            const double span = samples[i + 1].time - samples[i].time;
            const float u = span > 1e-7 ? float((t - samples[i].time) / span) : 0.0f;
            return anim_layers::quat_slerp(samples[i].q, samples[i + 1].q, u);
        }
    }
    return samples.back().q;
}

float sample_scalar_at(const std::vector<ScalarSample>& samples, double t) noexcept {
    if (samples.empty())
        return 0.0f;
    if (t <= samples.front().time)
        return samples.front().value;
    if (t >= samples.back().time)
        return samples.back().value;
    for (std::size_t i = 0; i + 1 < samples.size(); ++i) {
        if (t >= samples[i].time && t <= samples[i + 1].time) {
            const double span = samples[i + 1].time - samples[i].time;
            const float u = span > 1e-7 ? float((t - samples[i].time) / span) : 0.0f;
            return samples[i].value + (samples[i + 1].value - samples[i].value) * u;
        }
    }
    return samples.back().value;
}

void rdp_quat_recurse(const std::vector<QuatSample>& s, std::size_t lo, std::size_t hi,
                      float tol_rad, std::vector<bool>& keep) {
    if (hi <= lo + 1)
        return;
    const double span = s[hi].time - s[lo].time;
    float best_err = -1.0f;
    std::size_t best_idx = lo;
    for (std::size_t i = lo + 1; i < hi; ++i) {
        const float u = span > 1e-7 ? float((s[i].time - s[lo].time) / span) : 0.0f;
        const rig::Quat interp = anim_layers::quat_slerp(s[lo].q, s[hi].q, u);
        const float err = geodesic_angle_rad(s[i].q, interp);
        if (err > best_err) {
            best_err = err;
            best_idx = i;
        }
    }
    if (best_err > tol_rad) {
        keep[best_idx] = true;
        rdp_quat_recurse(s, lo, best_idx, tol_rad, keep);
        rdp_quat_recurse(s, best_idx, hi, tol_rad, keep);
    }
}

void rdp_scalar_recurse(const std::vector<ScalarSample>& s, std::size_t lo, std::size_t hi,
                        float tol, std::vector<bool>& keep) {
    if (hi <= lo + 1)
        return;
    const double span = s[hi].time - s[lo].time;
    float best_err = -1.0f;
    std::size_t best_idx = lo;
    for (std::size_t i = lo + 1; i < hi; ++i) {
        const float u = span > 1e-7 ? float((s[i].time - s[lo].time) / span) : 0.0f;
        const float interp = s[lo].value + (s[hi].value - s[lo].value) * u;
        const float err = std::abs(s[i].value - interp);
        if (err > best_err) {
            best_err = err;
            best_idx = i;
        }
    }
    if (best_err > tol) {
        keep[best_idx] = true;
        rdp_scalar_recurse(s, lo, best_idx, tol, keep);
        rdp_scalar_recurse(s, best_idx, hi, tol, keep);
    }
}

} // namespace

float feather_weight(double t, const FeatherWindow& w) noexcept {
    if (t <= w.t0 || t >= w.t3)
        return 0.0f;
    if (t >= w.t1 && t <= w.t2)
        return 1.0f;
    if (t < w.t1) {
        const double span = w.t1 - w.t0;
        return span > 1e-9 ? shape_ramp(float((t - w.t0) / span), w.falloff) : 1.0f;
    }
    const double span = w.t3 - w.t2;
    return span > 1e-9 ? shape_ramp(float((w.t3 - t) / span), w.falloff) : 1.0f;
}

void unwrap_euler_deg(std::vector<std::array<float, 3>>& euler_samples) noexcept {
    for (std::size_t i = 1; i < euler_samples.size(); ++i) {
        for (int axis = 0; axis < 3; ++axis) {
            float prev = euler_samples[i - 1][axis];
            float cur = euler_samples[i][axis];
            while (cur - prev > 180.0f)
                cur -= 360.0f;
            while (cur - prev < -180.0f)
                cur += 360.0f;
            euler_samples[i][axis] = cur;
        }
    }
}

float geodesic_angle_rad(const rig::Quat& a_in, const rig::Quat& b_in) noexcept {
    const rig::Quat a = normalize_q(a_in);
    const rig::Quat b = normalize_q(b_in);
    const float d = std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
    return 2.0f * std::acos(std::clamp(d, 0.0f, 1.0f));
}

std::vector<QuatSample> apply_quat_filter(const std::vector<QuatSample>& samples,
                                          FilterKind filter, const FeatherWindow& window,
                                          float strength, double playhead_time,
                                          std::uint32_t seed,
                                          std::vector<std::size_t>* kept_indices) {
    if (samples.empty())
        return {};
    std::vector<QuatSample> out = samples;
    const float s = clamp01(strength);

    if (filter == FilterKind::GeodesicRdp) {
        const float tol_deg = 0.25f + s * 14.75f; // 0.25..15 degrees
        const float tol_rad = tol_deg * (kPi / 180.0f);
        std::vector<bool> keep(samples.size(), false);
        keep.front() = keep.back() = true;
        // Preserve keys outside the feathered window untouched.
        std::size_t lo = samples.size(), hi = 0;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            if (feather_weight(samples[i].time, window) <= 1e-4f) {
                keep[i] = true;
            } else {
                lo = std::min(lo, i);
                hi = std::max(hi, i);
            }
        }
        if (lo < hi) {
            keep[lo] = keep[hi] = true;
            rdp_quat_recurse(samples, lo, hi, tol_rad, keep);
        }
        std::vector<QuatSample> reduced;
        if (kept_indices)
            kept_indices->clear();
        for (std::size_t i = 0; i < samples.size(); ++i) {
            if (keep[i]) {
                reduced.push_back(samples[i]);
                if (kept_indices)
                    kept_indices->push_back(i);
            }
        }
        return reduced;
    }

    const rig::Quat playhead_q =
        filter == FilterKind::BlendPlayhead ? sample_quat_at(samples, playhead_time) : rig::Quat{};
    const int radius = std::max(1, int(std::round(1.0f + s * 4.0f)));

    for (std::size_t i = 0; i < samples.size(); ++i) {
        const float fw = feather_weight(samples[i].time, window);
        if (fw <= 1e-5f)
            continue;
        const float w = fw * s;
        switch (filter) {
        case FilterKind::FrechetSmooth: {
            std::vector<rig::Quat> nb;
            std::vector<float> nw;
            const std::size_t b0 = i > std::size_t(radius) ? i - std::size_t(radius) : 0;
            const std::size_t b1 = std::min(samples.size() - 1, i + std::size_t(radius));
            for (std::size_t j = b0; j <= b1; ++j) {
                const float dist = float(std::abs(int(j) - int(i))) / float(radius + 1);
                nb.push_back(samples[j].q);
                nw.push_back(1.0f - 0.7f * dist);
            }
            const rig::Quat target = frechet_mean(nb, nw);
            out[i].q = anim_layers::quat_slerp(samples[i].q, target, w);
            break;
        }
        case FilterKind::Jitter: {
            const float amp_rad = (s * 12.0f) * (kPi / 180.0f) * fw;
            const std::array<float, 3> delta{
                det_noise(std::uint32_t(i), 0u, seed) * amp_rad,
                det_noise(std::uint32_t(i), 1u, seed) * amp_rad,
                det_noise(std::uint32_t(i), 2u, seed) * amp_rad,
            };
            out[i].q = anim_layers::quat_mul(samples[i].q, quat_exp(delta));
            break;
        }
        case FilterKind::Round: {
            if (i > 0 && i + 1 < samples.size()) {
                const rig::Quat mid = anim_layers::quat_slerp(samples[i - 1].q, samples[i + 1].q, 0.5f);
                out[i].q = anim_layers::quat_slerp(samples[i].q, mid, w * 0.75f);
            }
            break;
        }
        case FilterKind::BlendDefault:
            out[i].q = anim_layers::quat_slerp(samples[i].q, rig::Quat{0, 0, 0, 1}, w);
            break;
        case FilterKind::BlendPlayhead:
            out[i].q = anim_layers::quat_slerp(samples[i].q, playhead_q, w);
            break;
        default:
            break;
        }
    }
    if (kept_indices) {
        kept_indices->resize(out.size());
        for (std::size_t i = 0; i < out.size(); ++i)
            (*kept_indices)[i] = i;
    }
    return out;
}

std::vector<ScalarSample> apply_scalar_filter(const std::vector<ScalarSample>& samples,
                                              FilterKind filter, const FeatherWindow& window,
                                              float strength, float default_value,
                                              double playhead_time, std::uint32_t seed,
                                              std::vector<std::size_t>* kept_indices) {
    if (samples.empty())
        return {};
    std::vector<ScalarSample> out = samples;
    const float s = clamp01(strength);

    if (filter == FilterKind::GeodesicRdp) {
        float vmin = samples[0].value, vmax = samples[0].value;
        for (const auto& sp : samples) {
            vmin = std::min(vmin, sp.value);
            vmax = std::max(vmax, sp.value);
        }
        const float span_v = std::max(1.0f, vmax - vmin);
        const float tol = (0.005f + s * 0.145f) * span_v;
        std::vector<bool> keep(samples.size(), false);
        keep.front() = keep.back() = true;
        std::size_t lo = samples.size(), hi = 0;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            if (feather_weight(samples[i].time, window) <= 1e-4f) {
                keep[i] = true;
            } else {
                lo = std::min(lo, i);
                hi = std::max(hi, i);
            }
        }
        if (lo < hi) {
            keep[lo] = keep[hi] = true;
            rdp_scalar_recurse(samples, lo, hi, tol, keep);
        }
        std::vector<ScalarSample> reduced;
        if (kept_indices)
            kept_indices->clear();
        for (std::size_t i = 0; i < samples.size(); ++i) {
            if (keep[i]) {
                reduced.push_back(samples[i]);
                if (kept_indices)
                    kept_indices->push_back(i);
            }
        }
        return reduced;
    }

    const float playhead_v =
        filter == FilterKind::BlendPlayhead ? sample_scalar_at(samples, playhead_time) : 0.0f;
    const int radius = std::max(1, int(std::round(1.0f + s * 4.0f)));

    for (std::size_t i = 0; i < samples.size(); ++i) {
        const float fw = feather_weight(samples[i].time, window);
        if (fw <= 1e-5f)
            continue;
        const float w = fw * s;
        switch (filter) {
        case FilterKind::FrechetSmooth: {
            float acc = 0.0f, wsum = 0.0f;
            const std::size_t b0 = i > std::size_t(radius) ? i - std::size_t(radius) : 0;
            const std::size_t b1 = std::min(samples.size() - 1, i + std::size_t(radius));
            for (std::size_t j = b0; j <= b1; ++j) {
                const float dist = float(std::abs(int(j) - int(i))) / float(radius + 1);
                const float gw = 1.0f - 0.7f * dist;
                acc += samples[j].value * gw;
                wsum += gw;
            }
            const float target = wsum > 1e-8f ? (acc / wsum) : samples[i].value;
            out[i].value = samples[i].value + (target - samples[i].value) * w;
            break;
        }
        case FilterKind::Jitter:
            out[i].value = samples[i].value + det_noise(std::uint32_t(i), 0u, seed) * s * 0.25f * fw;
            break;
        case FilterKind::Round:
            if (i > 0 && i + 1 < samples.size()) {
                const float mid = 0.5f * (samples[i - 1].value + samples[i + 1].value);
                out[i].value = samples[i].value + (mid - samples[i].value) * (w * 0.75f);
            }
            break;
        case FilterKind::BlendDefault:
            out[i].value = samples[i].value + (default_value - samples[i].value) * w;
            break;
        case FilterKind::BlendPlayhead:
            out[i].value = samples[i].value + (playhead_v - samples[i].value) * w;
            break;
        default:
            break;
        }
    }
    if (kept_indices) {
        kept_indices->resize(out.size());
        for (std::size_t i = 0; i < out.size(); ++i)
            (*kept_indices)[i] = i;
    }
    return out;
}

} // namespace dolly::curve_sculpt
