#include "dolly_pov_smooth_runtime.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace dolly::pov_smooth {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kRadToDeg = 180.0 / kPi;

double wrap180(double deg) noexcept {
    if (!std::isfinite(deg))
        return 0.0;
    return deg - 360.0 * std::floor((deg + 180.0) / 360.0);
}

void euler_to_quat(double pitch_deg, double yaw_deg, double roll_deg, double q[4]) noexcept {
    const double hp = pitch_deg * (kDegToRad * 0.5);
    const double hy = yaw_deg * (kDegToRad * 0.5);
    const double hr = roll_deg * (kDegToRad * 0.5);
    const double sp = std::sin(hp), cp = std::cos(hp);
    const double sy = std::sin(hy), cy = std::cos(hy);
    const double sr = std::sin(hr), cr = std::cos(hr);
    const double x = sr * cp * cy - cr * sp * sy;
    const double y = cr * sp * cy + sr * cp * sy;
    const double z = cr * cp * sy - sr * sp * cy;
    const double w = cr * cp * cy + sr * sp * sy;
    const double norm = std::sqrt(x * x + y * y + z * z + w * w);
    if (norm <= 1e-12) {
        q[0] = 0.0;
        q[1] = 0.0;
        q[2] = 0.0;
        q[3] = 1.0;
        return;
    }
    const double inv = 1.0 / norm;
    q[0] = x * inv;
    q[1] = y * inv;
    q[2] = z * inv;
    q[3] = w * inv;
}

void quat_to_euler(const double q[4], double out[3]) noexcept {
    const double norm = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (norm <= 1e-12) {
        out[0] = out[1] = out[2] = 0.0;
        return;
    }
    const double inv = 1.0 / norm;
    const double x = q[0] * inv, y = q[1] * inv, z = q[2] * inv, w = q[3] * inv;
    const double sinp = std::clamp(2.0 * (w * y - x * z), -1.0, 1.0);
    if (sinp >= 1.0 - 1e-7) {
        out[0] = 90.0;
        out[1] = wrap180(std::atan2(2.0 * (w * z - x * y), 1.0 - 2.0 * (x * x + z * z)) * kRadToDeg);
        out[2] = 0.0;
        return;
    }
    if (sinp <= -1.0 + 1e-7) {
        out[0] = -90.0;
        out[1] = wrap180(std::atan2(2.0 * (w * z - x * y), 1.0 - 2.0 * (x * x + z * z)) * kRadToDeg);
        out[2] = 0.0;
        return;
    }
    out[0] = std::asin(sinp) * kRadToDeg;
    out[1] = wrap180(std::atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z)) * kRadToDeg);
    out[2] = wrap180(std::atan2(2.0 * (w * x + y * z), 1.0 - 2.0 * (x * x + y * y)) * kRadToDeg);
}

double quat_angle_deg(const double a[4], const double b[4]) noexcept {
    const double dot = std::clamp(
        std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]), 0.0, 1.0);
    return 2.0 * std::acos(dot) * kRadToDeg;
}

void quat_slerp(const double a[4], const double b[4], double t, double out[4]) noexcept {
    if (t <= 0.0) {
        std::memcpy(out, a, sizeof(double) * 4);
        return;
    }
    if (t >= 1.0) {
        std::memcpy(out, b, sizeof(double) * 4);
        return;
    }
    double bx = b[0], by = b[1], bz = b[2], bw = b[3];
    double dot = a[0] * bx + a[1] * by + a[2] * bz + a[3] * bw;
    if (dot < 0.0) {
        bx = -bx;
        by = -by;
        bz = -bz;
        bw = -bw;
        dot = -dot;
    }
    double x = 0.0, y = 0.0, z = 0.0, w = 1.0;
    if (dot > 0.999995) {
        x = a[0] + (bx - a[0]) * t;
        y = a[1] + (by - a[1]) * t;
        z = a[2] + (bz - a[2]) * t;
        w = a[3] + (bw - a[3]) * t;
    } else {
        const double theta = std::acos(std::min(1.0, dot));
        const double sin_t = std::sin(theta);
        const double w0 = std::sin((1.0 - t) * theta) / sin_t;
        const double w1 = std::sin(t * theta) / sin_t;
        x = a[0] * w0 + bx * w1;
        y = a[1] * w0 + by * w1;
        z = a[2] * w0 + bz * w1;
        w = a[3] * w0 + bw * w1;
    }
    const double inv = 1.0 / std::max(1e-12, std::sqrt(x * x + y * y + z * z + w * w));
    out[0] = x * inv;
    out[1] = y * inv;
    out[2] = z * inv;
    out[3] = w * inv;
}

void clamp_quat_deviation(const double raw_q[4], const double smooth_q[4], double limit_deg,
                          double out[4]) noexcept {
    if (limit_deg <= 0.0) {
        std::memcpy(out, raw_q, sizeof(double) * 4);
        return;
    }
    if (limit_deg >= 180.0) {
        std::memcpy(out, smooth_q, sizeof(double) * 4);
        return;
    }
    const double ang = quat_angle_deg(raw_q, smooth_q);
    if (ang <= limit_deg || ang <= 1e-9) {
        std::memcpy(out, smooth_q, sizeof(double) * 4);
        return;
    }
    quat_slerp(raw_q, smooth_q, limit_deg / ang, out);
}

double smoothstep(double edge0, double edge1, double x) noexcept {
    if (edge1 <= edge0)
        return (x >= edge1) ? 1.0 : 0.0;
    const double u = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return u * u * (3.0 - 2.0 * u);
}

std::shared_ptr<const SidecarCurve> gCachedSidecar;

#ifdef _WIN32
HANDLE gMappingHandle = nullptr;
const unsigned char* gMappingMem = nullptr;
std::size_t gMappedBytes = 0;
std::uint32_t gMappingSeq = 0;
bool gHaveSeq = false;
ULONGLONG gNextProbeTick = 0;

// Plain C-stack SEH helpers: no unwindable C++ objects inside __try.
bool seh_read_seq(const unsigned char* mem, std::uint32_t& out_seq) noexcept {
#if defined(_MSC_VER)
    __try {
        const LONG v = *reinterpret_cast<const volatile LONG*>(mem + 8);
        MemoryBarrier();
        out_seq = static_cast<std::uint32_t>(v);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    const LONG v = *reinterpret_cast<const volatile LONG*>(mem + 8);
    MemoryBarrier();
    out_seq = static_cast<std::uint32_t>(v);
    return true;
#endif
}

bool seh_copy_bytes(void* dst, const void* src, std::size_t n) noexcept {
#if defined(_MSC_VER)
    __try {
        std::memcpy(dst, src, n);
        MemoryBarrier();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    std::memcpy(dst, src, n);
    MemoryBarrier();
    return true;
#endif
}

void close_mapping() noexcept {
    if (gMappingMem) {
        UnmapViewOfFile(gMappingMem);
        gMappingMem = nullptr;
    }
    if (gMappingHandle) {
        CloseHandle(gMappingHandle);
        gMappingHandle = nullptr;
    }
    gMappedBytes = 0;
    gMappingSeq = 0;
    gHaveSeq = false;
}
#endif

} // namespace

bool decode_sidecar(const unsigned char* data, std::size_t size, SidecarCurve& out) noexcept {
    if (!data || size < sizeof(pov_smooth_wire::SidecarHeader) || size > kMaxSidecarBytes)
        return false;
    pov_smooth_wire::SidecarHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (std::memcmp(hdr.magic, pov_smooth_wire::kSidecarMagic,
                    sizeof(pov_smooth_wire::kSidecarMagic)) != 0 ||
        hdr.abi != pov_smooth_wire::kSidecarAbi || (hdr.sequence & 1u) != 0u ||
        hdr.sample_count > pov_smooth_wire::kMaxSidecarSamples ||
        !std::isfinite(hdr.tick_rate) || hdr.tick_rate < 1.0f || hdr.tick_rate > 512.0f)
        return false;

    const std::size_t need = sizeof(pov_smooth_wire::SidecarHeader) +
                             std::size_t(hdr.sample_count) * sizeof(pov_smooth_wire::SidecarSample);
    if (size < need)
        return false;

    try {
        SidecarCurve curve;
        curve.sequence = hdr.sequence;
        curve.target_slot = hdr.target_slot;
        curve.first_tick = hdr.first_tick;
        curve.tick_rate = hdr.tick_rate;
        curve.samples.resize(hdr.sample_count);
        if (hdr.sample_count > 0) {
            std::memcpy(curve.samples.data(), data + sizeof(pov_smooth_wire::SidecarHeader),
                        std::size_t(hdr.sample_count) * sizeof(pov_smooth_wire::SidecarSample));
            for (std::uint32_t i = 0; i < hdr.sample_count; ++i) {
                const auto& s = curve.samples[i];
                if (!std::isfinite(s.pitch) || !std::isfinite(s.yaw) || !std::isfinite(s.roll))
                    return false;
                if (i > 0 && s.tick < curve.samples[i - 1].tick)
                    return false;
            }
        }
        out = std::move(curve);
        return true;
    } catch (...) {
        return false;
    }
}

std::shared_ptr<const SidecarCurve> current_sidecar() noexcept {
    return std::atomic_load(&gCachedSidecar);
}

void set_sidecar_for_test(std::shared_ptr<const SidecarCurve> curve) noexcept {
    std::atomic_store(&gCachedSidecar, std::move(curve));
}

void worker_tick(const wchar_t* base_mapping, bool connected) noexcept {
#ifdef _WIN32
    if (!connected || !base_mapping || !*base_mapping) {
        close_mapping();
        gNextProbeTick = 0;
        std::atomic_store(&gCachedSidecar, std::shared_ptr<const SidecarCurve>{});
        return;
    }

    if (!gMappingMem) {
        const ULONGLONG now = GetTickCount64();
        if (now < gNextProbeTick)
            return;
        gNextProbeTick = now + 250;
        try {
            std::wstring name(base_mapping);
            name += L".pov_smooth";
            HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
            if (!h)
                return;
            const auto* mem =
                static_cast<const unsigned char*>(MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0));
            if (!mem) {
                CloseHandle(h);
                return;
            }
            MEMORY_BASIC_INFORMATION mbi{};
            const std::size_t mapped =
                VirtualQuery(mem, &mbi, sizeof(mbi))
                    ? std::min<std::size_t>(mbi.RegionSize, kMaxSidecarBytes)
                    : 0;
            if (mapped < sizeof(pov_smooth_wire::SidecarHeader)) {
                UnmapViewOfFile(mem);
                CloseHandle(h);
                return;
            }
            gMappingHandle = h;
            gMappingMem = mem;
            gMappedBytes = mapped;
            gMappingSeq = 0;
            gHaveSeq = false;
        } catch (...) {
            close_mapping();
            return;
        }
    }

    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        std::uint32_t seq0 = 0;
        if (!seh_read_seq(gMappingMem, seq0)) {
            close_mapping();
            return;
        }
        if (!seq0 || (seq0 & 1u))
            return;
        if (gHaveSeq && seq0 == gMappingSeq)
            return;

        pov_smooth_wire::SidecarHeader hdr{};
        if (!seh_copy_bytes(&hdr, gMappingMem, sizeof(hdr))) {
            close_mapping();
            return;
        }
        std::uint32_t seq_check = 0;
        if (!seh_read_seq(gMappingMem, seq_check) || seq_check != seq0 || hdr.sequence != seq0)
            continue;

        bool magic_zero = true;
        for (char c : hdr.magic) {
            if (c != '\0') {
                magic_zero = false;
                break;
            }
        }
        if (magic_zero) {
            std::atomic_store(&gCachedSidecar, std::shared_ptr<const SidecarCurve>{});
            close_mapping();
            gNextProbeTick = GetTickCount64() + 250;
            return;
        }

        if (std::memcmp(hdr.magic, pov_smooth_wire::kSidecarMagic,
                        sizeof(pov_smooth_wire::kSidecarMagic)) != 0 ||
            hdr.abi != pov_smooth_wire::kSidecarAbi ||
            hdr.sample_count > pov_smooth_wire::kMaxSidecarSamples) {
            gMappingSeq = seq0;
            gHaveSeq = true;
            return;
        }

        const std::size_t total_bytes =
            sizeof(pov_smooth_wire::SidecarHeader) +
            std::size_t(hdr.sample_count) * sizeof(pov_smooth_wire::SidecarSample);
        if (total_bytes > gMappedBytes) {
            // Sidecar grew; close and re-open immediately on next tick.
            close_mapping();
            gNextProbeTick = 0;
            return;
        }

        try {
            std::vector<unsigned char> buf(total_bytes);
            if (!seh_copy_bytes(buf.data(), gMappingMem, total_bytes)) {
                close_mapping();
                return;
            }
            std::uint32_t seq1 = 0;
            if (!seh_read_seq(gMappingMem, seq1) || seq1 != seq0 ||
                std::memcmp(buf.data(), &hdr, sizeof(hdr)) != 0)
                continue;

            auto curve = std::make_shared<SidecarCurve>();
            if (decode_sidecar(buf.data(), buf.size(), *curve)) {
                std::atomic_store(&gCachedSidecar,
                                  std::shared_ptr<const SidecarCurve>(std::move(curve)));
            } else {
                std::atomic_store(&gCachedSidecar, std::shared_ptr<const SidecarCurve>{});
            }
            gMappingSeq = seq0;
            gHaveSeq = true;
            return;
        } catch (...) {
            return;
        }
    }
#else
    (void)base_mapping;
    if (!connected)
        std::atomic_store(&gCachedSidecar, std::shared_ptr<const SidecarCurve>{});
#endif
}

bool sample_curve(const SidecarCurve& curve, double replay_tick, double out_angles[3]) noexcept {
    if (curve.samples.empty() || !std::isfinite(replay_tick))
        return false;
    const auto& samples = curve.samples;
    const double t_first = double(samples.front().tick);
    const double t_last = double(samples.back().tick);
    // Treat out-of-span replay ticks as absent so callers fall back cleanly.
    if (replay_tick < t_first - 2.0 || replay_tick > t_last + 2.0)
        return false;

    if (samples.size() == 1 || replay_tick <= t_first) {
        out_angles[0] = double(samples.front().pitch);
        out_angles[1] = double(samples.front().yaw);
        out_angles[2] = double(samples.front().roll);
        return true;
    }
    if (replay_tick >= t_last) {
        out_angles[0] = double(samples.back().pitch);
        out_angles[1] = double(samples.back().yaw);
        out_angles[2] = double(samples.back().roll);
        return true;
    }

    auto it = std::lower_bound(
        samples.begin(), samples.end(), replay_tick,
        [](const pov_smooth_wire::SidecarSample& s, double tk) { return double(s.tick) < tk; });
    if (it == samples.begin()) {
        out_angles[0] = double(it->pitch);
        out_angles[1] = double(it->yaw);
        out_angles[2] = double(it->roll);
        return true;
    }
    if (it == samples.end()) {
        out_angles[0] = double(samples.back().pitch);
        out_angles[1] = double(samples.back().yaw);
        out_angles[2] = double(samples.back().roll);
        return true;
    }

    const auto& s1 = *it;
    const auto& s0 = *(it - 1);
    const double span = double(s1.tick) - double(s0.tick);
    const double u = (span > 1e-6) ? std::clamp((replay_tick - double(s0.tick)) / span, 0.0, 1.0)
                                   : 0.0;
    double q0[4], q1[4], qm[4];
    euler_to_quat(double(s0.pitch), double(s0.yaw), double(s0.roll), q0);
    euler_to_quat(double(s1.pitch), double(s1.yaw), double(s1.roll), q1);
    quat_slerp(q0, q1, u, qm);
    quat_to_euler(qm, out_angles);
    return true;
}

SampleResult evaluate(const pov_smooth_wire::Config& cfg, const double raw_angles[3],
                      double replay_tick, double dt_s, CausalState& causal_state,
                      const SidecarCurve* explicit_curve) noexcept {
    SampleResult res{};
    const double rp = (raw_angles && std::isfinite(raw_angles[0])) ? raw_angles[0] : 0.0;
    const double ry = (raw_angles && std::isfinite(raw_angles[1])) ? raw_angles[1] : 0.0;
    const double rr = (raw_angles && std::isfinite(raw_angles[2])) ? raw_angles[2] : 0.0;
    res.pitch = rp;
    res.yaw = ry;
    res.roll = rr;

    if (!cfg.active()) {
        causal_state.reset();
        return res;
    }

    double raw_q[4];
    euler_to_quat(rp, ry, rr, raw_q);

    // 1. Prefer the zero-phase DLYPVS01 sidecar when ready and covering replay_tick.
    if (cfg.use_sidecar && cfg.lookahead_ready) {
        std::shared_ptr<const SidecarCurve> held;
        const SidecarCurve* curve = explicit_curve;
        if (!curve) {
            held = current_sidecar();
            curve = held.get();
        }
        if (curve && !curve->samples.empty() &&
            (cfg.target_slot == 0 || curve->target_slot == 0 ||
             curve->target_slot == cfg.target_slot)) {
            double sidecar_angles[3]{0.0, 0.0, 0.0};
            if (sample_curve(*curve, replay_tick, sidecar_angles)) {
                double sc_q[4], clamped_q[4], out_ang[3];
                euler_to_quat(sidecar_angles[0], sidecar_angles[1], sidecar_angles[2], sc_q);
                clamp_quat_deviation(raw_q, sc_q, double(cfg.limit_deg), clamped_q);
                // Keep causal_state aligned so fallback has zero pop if sidecar drops out.
                std::memcpy(causal_state.q, clamped_q, sizeof(double) * 4);
                causal_state.primed = true;
                causal_state.last_slot = cfg.target_slot;
                quat_to_euler(clamped_q, out_ang);
                res.pitch = out_ang[0];
                res.yaw = out_ang[1];
                res.roll = out_ang[2];
                res.used_sidecar = true;
                return res;
            }
        }
    }

    // 2. Graceful causal exponential quaternion smoothing fallback.
    if (!causal_state.primed || !std::isfinite(dt_s) || dt_s < 0.0 || dt_s > 0.5 ||
        causal_state.last_slot != cfg.target_slot) {
        std::memcpy(causal_state.q, raw_q, sizeof(double) * 4);
        causal_state.primed = true;
        causal_state.last_slot = cfg.target_slot;
        return res;
    }

    if (dt_s > 0.0) {
        double tau = (double(cfg.lookahead_ms) / 1000.0) * double(cfg.amount) * 0.5;
        if (tau > 1e-6) {
            const double omega = quat_angle_deg(causal_state.q, raw_q) / dt_s;
            if (cfg.small_jitter > 1e-6f) {
                const double ratio = omega / 28.0;
                tau *= 1.0 + 1.6 * double(cfg.small_jitter) * std::exp(-(ratio * ratio));
            }
            if (cfg.flick_guard > 1e-6f) {
                const double flick = smoothstep(90.0, 420.0, omega);
                tau *= std::max(0.05, 1.0 - 0.90 * double(cfg.flick_guard) * flick);
            }
            const double alpha = 1.0 - std::exp(-dt_s / std::max(1e-4, tau));
            double next_q[4];
            quat_slerp(causal_state.q, raw_q, alpha, next_q);
            std::memcpy(causal_state.q, next_q, sizeof(double) * 4);
        } else {
            std::memcpy(causal_state.q, raw_q, sizeof(double) * 4);
        }
    }

    double clamped_q[4], out_ang[3];
    clamp_quat_deviation(raw_q, causal_state.q, double(cfg.limit_deg), clamped_q);
    std::memcpy(causal_state.q, clamped_q, sizeof(double) * 4);
    quat_to_euler(clamped_q, out_ang);
    res.pitch = out_ang[0];
    res.yaw = out_ang[1];
    res.roll = out_ang[2];
    res.used_sidecar = false;
    return res;
}

} // namespace dolly::pov_smooth
