#pragma once
// Keyframed speed multiplier curve over shot time (dolly/speed_curve.py).
//
// speed(t_shot) is how many shot seconds pass per output second,
// dt_shot / dt_out = e(t_shot), e = clamp(gain * s, kSpeedMin, kSpeedMax).
// The authored curve is a polyline in shot time (a smooth segment is
// kSmoothSteps linear sub-pieces of a smoothstep), so the output time and its
// inverse are closed-form per piece (log1p / expm1). This header mirrors the
// Python reference line for line, so both sides agree to rounding.
//
// Map::compile builds the map from authored keys (the docks and the sandbox
// clock); Map::load reads the DLYSPD01 block of a DLYSHOT5 shot, whose gain
// is baked in. valid_action checks scene_anim_speed (242) payloads.
//
// Engine-free and header-only.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dolly::speed_curve {

inline constexpr double kSpeedMin = 0.05;
inline constexpr double kSpeedMax = 4.0;
inline constexpr double kSpeedKeyGap = 0.01;
inline constexpr double kTimeLimit = 86400.0;
inline constexpr std::size_t kMaxKeys = 64;
inline constexpr std::size_t kMaxPieces = 4096;
inline constexpr int kSmoothSteps = 16;
inline constexpr char kBlockMagic[8] = {'D', 'L', 'Y', 'S', 'P', 'D', '0', '1'};
inline constexpr std::uint32_t kBlockAbi = 1;
inline constexpr std::size_t kHeaderBytes = 32;
inline constexpr std::size_t kPieceBytes = 40;

// Key eases (wire ids of dolly.path.SPEED_EASES).
enum Ease : std::uint32_t { kEaseLinear = 0, kEaseSmooth = 1, kEaseStep = 2, kEases = 3 };

// scene_anim_speed (242) ops in pose[0].
enum Op : std::uint32_t { kOpAdd = 0, kOpEdit = 1, kOpEase = 2, kOpDelete = 3, kOpReset = 4,
                          kOps = 5 };

struct Key {
    double time = 0;
    double speed = 1;
    std::uint32_t ease = kEaseSmooth;
};

struct Piece {
    double begin = 0, end = 0, e0 = 1, e1 = 1, out0 = 0;
};

struct Point {
    double t = 0, s = 1;
};

// Breakpoints (t, s) of the authored curve on [0, duration] (gain 1, unclamped).
inline std::vector<Point> points(const Key* keys, std::size_t n, double duration) {
    std::vector<Point> pts;
    if (!keys || n == 0) {
        pts.push_back({0.0, 1.0});
        pts.push_back({duration, 1.0});
        return pts;
    }
    if (keys[0].time > 0)
        pts.push_back({0.0, keys[0].speed});
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const Key& a = keys[i];
        const Key& b = keys[i + 1];
        if (a.ease == kEaseStep) {
            pts.push_back({a.time, a.speed});
            pts.push_back({b.time, a.speed});
        } else if (a.ease == kEaseLinear) {
            pts.push_back({a.time, a.speed});
        } else {
            for (int j = 0; j < kSmoothSteps; ++j) {
                const double u = double(j) / kSmoothSteps;
                pts.push_back({a.time + (b.time - a.time) * u,
                               a.speed + (b.speed - a.speed) * (u * u * (3 - 2 * u))});
            }
        }
    }
    pts.push_back({keys[n - 1].time, keys[n - 1].speed});
    if (keys[n - 1].time < duration)
        pts.push_back({duration, keys[n - 1].speed});
    return pts;
}

// Output seconds of a linear piece of length dt from speed e0 to e1.
inline double span_out(double dt, double e0, double e1) noexcept {
    const double r = (e1 - e0) / e0;
    return dt / e0 * (std::fabs(r) > 1e-9 ? std::log1p(r) / r : 1 - r / 2);
}

class Map {
public:
    // The map of `keys` over [0, duration] at `gain` (dolly.speed_curve.compile_map).
    bool compile(const Key* keys, std::size_t n, double duration, double gain = 1.0) {
        pieces_.clear();
        shot_duration_ = out_duration_ = 0;
        if (!std::isfinite(duration) || duration <= 0 || !std::isfinite(gain) || gain <= 0)
            return false;
        const auto pts = points(keys, n, duration);
        double out = 0;
        for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
            double a = pts[i].t, sa = pts[i].s, b = pts[i + 1].t, sb = pts[i + 1].s;
            if (b <= a || a >= duration)
                continue;
            if (b > duration) {  // a key past the shot end
                sb = sa + (sb - sa) * (duration - a) / (b - a);
                b = duration;
            }
            sa *= gain;
            sb *= gain;
            double cuts[4] = {a, 0, 0, 0};
            std::size_t count = 1;
            for (const double bound : {kSpeedMin, kSpeedMax})  // split where the clamp starts or ends
                if ((sa - bound) * (sb - bound) < 0)
                    cuts[count++] = a + (b - a) * (bound - sa) / (sb - sa);
            std::sort(cuts, cuts + count);
            cuts[count++] = b;
            for (std::size_t c = 0; c + 1 < count; ++c) {
                const double c0 = cuts[c], c1 = cuts[c + 1];
                if (c1 <= c0)
                    continue;
                const double e0 =
                    std::min(kSpeedMax, std::max(kSpeedMin, sa + (sb - sa) * (c0 - a) / (b - a)));
                const double e1 =
                    std::min(kSpeedMax, std::max(kSpeedMin, sa + (sb - sa) * (c1 - a) / (b - a)));
                pieces_.push_back({c0, c1, e0, e1, out});
                out += span_out(c1 - c0, e0, e1);
            }
        }
        if (pieces_.empty()) {
            const double speed =
                std::min(kSpeedMax, std::max(kSpeedMin, (n ? keys[n - 1].speed : 1.0) * gain));
            pieces_.push_back({0.0, duration, speed, speed, 0.0});
            out = duration / speed;
        }
        shot_duration_ = duration;
        out_duration_ = out;
        return true;
    }

    // A DLYSPD01 block (32-byte header + 40 bytes per piece); refuses anything
    // dolly.native_effects.compile_speed would not write.
    bool load(const void* data, std::size_t bytes) {
        pieces_.clear();
        shot_duration_ = out_duration_ = 0;
        if (!data || bytes < kHeaderBytes + kPieceBytes)
            return false;
        const auto* p = static_cast<const unsigned char*>(data);
        if (std::memcmp(p, kBlockMagic, 8))
            return false;
        std::uint32_t abi = 0, count = 0;
        double shot = 0, out = 0;
        std::memcpy(&abi, p + 8, 4);
        std::memcpy(&count, p + 12, 4);
        std::memcpy(&shot, p + 16, 8);
        std::memcpy(&out, p + 24, 8);
        if (abi != kBlockAbi || count < 1 || count > kMaxPieces ||
            bytes != kHeaderBytes + kPieceBytes * std::size_t(count) || !std::isfinite(shot) ||
            !std::isfinite(out) || shot <= 0 || out <= 0)
            return false;
        std::vector<Piece> pieces(count);
        double previous = 0, cumulative = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            Piece& piece = pieces[i];
            std::memcpy(&piece, p + kHeaderBytes + kPieceBytes * i, sizeof(Piece));
            for (const double v : {piece.begin, piece.end, piece.e0, piece.e1, piece.out0})
                if (!std::isfinite(v))
                    return false;
            if (piece.begin != previous || piece.end <= piece.begin || !valid_speed(piece.e0) ||
                !valid_speed(piece.e1) || std::fabs(piece.out0 - cumulative) > 1e-9)
                return false;
            cumulative += span_out(piece.end - piece.begin, piece.e0, piece.e1);
            previous = piece.end;
        }
        if (previous != shot || std::fabs(out - cumulative) > 1e-9)
            return false;
        pieces_ = std::move(pieces);
        shot_duration_ = shot;
        out_duration_ = out;
        return true;
    }

    bool empty() const noexcept { return pieces_.empty(); }
    const std::vector<Piece>& pieces() const noexcept { return pieces_; }
    double shot_duration() const noexcept { return shot_duration_; }
    double out_duration() const noexcept { return out_duration_; }

    double min_speed() const noexcept {
        double low = kSpeedMax;
        for (const Piece& p : pieces_)
            low = std::min(low, std::min(p.e0, p.e1));
        return pieces_.empty() ? 1.0 : low;
    }
    double max_speed() const noexcept {
        double high = kSpeedMin;
        for (const Piece& p : pieces_)
            high = std::max(high, std::max(p.e0, p.e1));
        return pieces_.empty() ? 1.0 : high;
    }

    // The effective speed at shot time t (right-continuous at a step).
    double speed_at(double t) const noexcept {
        if (pieces_.empty() || !std::isfinite(t))
            return 1.0;
        const Piece& p = pieces_[locate_begin(t)];
        const double u = std::clamp((t - p.begin) / (p.end - p.begin), 0.0, 1.0);
        return p.e0 + (p.e1 - p.e0) * u;
    }

    // Output seconds at shot time t.
    double out_time(double t) const noexcept {
        if (pieces_.empty())
            return t;
        if (t <= 0)
            return t / pieces_.front().e0;
        if (t >= shot_duration_)
            return out_duration_ + (t - shot_duration_) / pieces_.back().e1;
        const Piece& p = pieces_[locate_begin(t)];
        const double e = p.e0 + (p.e1 - p.e0) * (t - p.begin) / (p.end - p.begin);
        return p.out0 + span_out(t - p.begin, p.e0, e);
    }

    // Shot seconds at output time tau (the inverse of out_time).
    double shot_time(double tau) const noexcept {
        if (pieces_.empty())
            return tau;
        if (tau <= 0)
            return tau * pieces_.front().e0;
        if (tau >= out_duration_)
            return shot_duration_ + (tau - out_duration_) * pieces_.back().e1;
        std::size_t low = 0, high = pieces_.size();
        while (low < high) {  // bisect_right over out0
            const std::size_t middle = low + (high - low) / 2;
            if (pieces_[middle].out0 <= tau)
                low = middle + 1;
            else
                high = middle;
        }
        const Piece& p = pieces_[low ? low - 1 : 0];
        const double x = tau - p.out0;
        const double z = (p.e1 - p.e0) / (p.end - p.begin) * x;
        return std::min(p.end,
                        p.begin + p.e0 * x * (std::fabs(z) > 1e-9 ? std::expm1(z) / z : 1 + z / 2));
    }

    // The shot time d_out output seconds after shot time t.
    double advance(double t, double d_out) const noexcept {
        return shot_time(out_time(t) + d_out);
    }

    // Frames of a fixed-step take at fps.
    std::uint64_t frames(double fps) const noexcept {
        const double count = std::ceil(out_duration_ * fps - 1e-6);
        return count < 1 ? 1 : std::uint64_t(count);
    }

private:
    static bool valid_speed(double v) noexcept {
        return v >= kSpeedMin - 1e-9 && v <= kSpeedMax + 1e-9;
    }
    // bisect_right over piece begins, clamped to a valid piece.
    std::size_t locate_begin(double t) const noexcept {
        std::size_t low = 0, high = pieces_.size();
        while (low < high) {
            const std::size_t middle = low + (high - low) / 2;
            if (pieces_[middle].begin <= t)
                low = middle + 1;
            else
                high = middle;
        }
        return low ? std::min(low - 1, pieces_.size() - 1) : 0;
    }

    std::vector<Piece> pieces_;
    double shot_duration_ = 0;
    double out_duration_ = 0;
};

// scene_anim_speed (242) payload, mirrored by dolly.speed_curve.valid_action.
// `pose` holds 7 values.
inline bool valid_action(double value, const double* pose) noexcept {
    if (!pose || !std::isfinite(value))
        return false;
    for (int i = 0; i < 7; ++i)
        if (!std::isfinite(pose[i]))
            return false;
    auto whole = [](double v, double low, double high) {
        return v == std::floor(v) && v >= low && v <= high;
    };
    auto zero = [&](int from, int to) {
        for (int i = from; i < to; ++i)
            if (pose[i] != 0.0)
                return false;
        return true;
    };
    auto speed = [](double v) { return v >= kSpeedMin - 1e-9 && v <= kSpeedMax + 1e-9; };
    if (!whole(pose[0], 0, kOps - 1))
        return false;
    const auto op = std::uint32_t(pose[0]);
    if (op == kOpAdd)
        return value == 0 && pose[1] >= 0 && pose[1] <= kTimeLimit &&
               (pose[2] == 0 || speed(pose[2])) && whole(pose[3], 0, kEases - 1) && zero(4, 7);
    if (!whole(value, 0, double(kMaxKeys - 1)))
        return false;
    if (op == kOpEdit)
        return pose[1] >= 0 && pose[1] <= kTimeLimit && speed(pose[2]) && zero(3, 6) &&
               (pose[6] == 0 || pose[6] == 1);
    if (op == kOpEase)
        return whole(pose[1], 0, kEases - 1) && zero(2, 7);
    if (op == kOpDelete)
        return zero(1, 7);
    return value == 0 && zero(1, 7);
}

}  // namespace dolly::speed_curve
