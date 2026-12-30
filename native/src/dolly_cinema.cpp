#include "dolly_cinema.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dolly::cinema {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kOctaveFreqs[3]{1.0, 2.03, 4.17};
constexpr double kOctaveWeights[3]{1.0, 0.45, 0.20};
constexpr double kOctaveNorm = 1.65;
constexpr double kWalkBob = 0.55, kWalkSway = 0.45;
struct Preset {
    double base;
    double amplitude[6];
};
constexpr Preset kPresets[kShakeCount]{
    {0.0, {0, 0, 0, 0, 0, 0}},
    {1.1, {0.6, 0.9, 0.7, 0.45, 0.55, 0.35}},
    {0.32, {0.15, 0.2, 0.9, 0.35, 0.15, 0.12}},
    {1.9, {0.4, 1.4, 2.2, 0.6, 0.5, 0.85}},
    {6.5, {1.8, 2.2, 2.0, 1.4, 1.2, 1.6}},
};
constexpr double kAspects[kAspectPresetCount]{0.0,        2.39,       2.0,        1.85,
                                              16.0 / 9.0, 9.0 / 16.0, 4.0 / 3.0, 1.0};
double radians(double degrees) noexcept { return degrees * (kPi / 180.0); }
double degrees(double radians) noexcept { return radians * (180.0 / kPi); }
bool within(double value, double low, double high) noexcept {
    return std::isfinite(value) && value >= low && value <= high;
}
double lattice(std::int64_t cell, std::uint32_t salt, std::uint32_t seed_hash) noexcept {
    const auto bits = std::uint32_t(std::uint64_t(cell) & 0xffffffffu);
    return double(splitmix32(bits ^ salt ^ seed_hash)) / 4294967295.0 * 2.0 - 1.0;
}
}

double anchor_offset_z(Anchor anchor) noexcept {
    switch (anchor) {
    case Anchor::Pelvis:
        return 36.0;
    case Anchor::Chest:
        return 52.0;
    case Anchor::Head:
        return 66.0;
    default:
        return 0.0;
    }
}

bool Settings::valid() const noexcept {
    if (!(std::uint32_t(look_at_anchor) < kAnchorCount && within(look_at_weight, 0.0, kWeightMax) &&
          within(look_at_offset[0], -kOffsetLimit, kOffsetLimit) &&
          within(look_at_offset[1], -kOffsetLimit, kOffsetLimit) &&
          within(look_at_offset[2], -kOffsetLimit, kOffsetLimit) &&
          std::uint32_t(focus_anchor) < kAnchorCount &&
          within(focus_offset, -kFocusOffsetLimit, kFocusOffsetLimit) &&
          within(focus_smoothing, 0.0, kSmoothingMax) && std::uint32_t(shake) < kShakeCount &&
          within(shake_intensity, 0.0, kIntensityMax) &&
          within(shake_speed, kSpeedMin, kSpeedMax) && shake_seed >= kSeedMin &&
          shake_seed <= kSeedMax && shake_key_count <= kMaxShakeKeys))
        return false;
    double prev_t = -1.0;
    for (std::uint32_t i = 0; i < shake_key_count; ++i) {
        const auto& k = shake_keys[i];
        if (!within(k.time, 0.0, kShakeKeyTimeMax) || !within(k.intensity, 0.0, kIntensityMax) ||
            !within(k.speed, kSpeedMin, kSpeedMax))
            return false;
        if (i > 0 && k.time <= prev_t)
            return false;
        prev_t = k.time;
    }
    return true;
}

bool decode(const Wire& wire, Settings& out) noexcept {
    if (std::memcmp(wire.magic, "DLYCINE1", 8) != 0 || wire.abi != kWireAbi || wire.flags ||
        wire.look_at_anchor >= kAnchorCount || wire.focus_anchor >= kAnchorCount ||
        wire.shake_preset >= kShakeCount)
        return false;
    Settings s;
    s.look_at_uid = wire.look_at_uid;
    s.look_at_anchor = Anchor(wire.look_at_anchor);
    s.look_at_weight = wire.look_at_weight;
    for (int i = 0; i < 3; ++i)
        s.look_at_offset[std::size_t(i)] = wire.look_at_offset[i];
    s.focus_uid = wire.focus_uid;
    s.focus_anchor = Anchor(wire.focus_anchor);
    s.focus_offset = wire.focus_offset;
    s.focus_smoothing = wire.focus_smoothing;
    s.shake = Shake(wire.shake_preset);
    s.shake_intensity = wire.shake_intensity;
    s.shake_speed = wire.shake_speed;
    s.shake_seed = wire.shake_seed;
    if (!s.valid())
        return false;
    out = s;
    return true;
}

bool decode(const void* data, std::size_t size, Settings& out) noexcept {
    if (!data || size < sizeof(Wire))
        return false;
    Wire wire{};
    std::memcpy(&wire, data, sizeof(Wire));
    Settings parsed{};
    if (!decode(wire, parsed))
        return false;
    if (size > sizeof(Wire)) {
        const auto* tail = static_cast<const std::uint8_t*>(data) + sizeof(Wire);
        if (!decode_shake_keys(tail, size - sizeof(Wire), parsed))
            return false;
    }
    out = parsed;
    return true;
}

bool decode_shake_keys(const void* data, std::size_t size, Settings& out) noexcept {
    constexpr std::size_t kHeaderBytes = 16;
    if (!data || size < kHeaderBytes)
        return false;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    if (std::memcmp(bytes, "DLYSHK1\0", 8) != 0)
        return false;
    std::uint16_t abi = 0, count = 0;
    std::memcpy(&abi, bytes + 12, 2);
    std::memcpy(&count, bytes + 14, 2);
    if (abi != kShakeKeysAbi || count > kMaxShakeKeys)
        return false;
    const std::size_t need = kHeaderBytes + std::size_t(count) * sizeof(ShakeKeyWire);
    if (size != need && size != sizeof(ShakeKeysWire))
        return false;
    std::array<ShakeKey, kMaxShakeKeys> keys{};
    double prev_t = -1.0;
    for (std::uint16_t i = 0; i < count; ++i) {
        ShakeKeyWire kw{};
        std::memcpy(&kw, bytes + kHeaderBytes + std::size_t(i) * sizeof(ShakeKeyWire),
                    sizeof(ShakeKeyWire));
        if (!within(kw.time, 0.0, kShakeKeyTimeMax) || !within(kw.intensity, 0.0, kIntensityMax) ||
            !within(kw.speed, kSpeedMin, kSpeedMax))
            return false;
        if (i > 0 && double(kw.time) <= prev_t)
            return false;
        prev_t = double(kw.time);
        keys[i] = ShakeKey{double(kw.time), double(kw.intensity), double(kw.speed)};
    }
    out.shake_key_count = count;
    out.shake_keys = keys;
    return true;
}

bool decode_shake_keys(const ShakeKeysWire& wire, Settings& out) noexcept {
    return decode_shake_keys(&wire, sizeof(wire), out);
}

ShakeKeysWire encode_shake_keys(const Settings& s, std::uint32_t sequence) noexcept {
    ShakeKeysWire wire{};
    std::memcpy(wire.magic, "DLYSHK1\0", 8);
    wire.sequence = sequence;
    wire.abi = kShakeKeysAbi;
    const std::uint32_t n = std::min<std::uint32_t>(s.shake_key_count, std::uint32_t(kMaxShakeKeys));
    wire.count = std::uint16_t(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        wire.keys[i].time = float(s.shake_keys[i].time);
        wire.keys[i].intensity = float(s.shake_keys[i].intensity);
        wire.keys[i].speed = float(s.shake_keys[i].speed);
    }
    return wire;
}

Wire encode(const Settings& s, std::uint32_t sequence) noexcept {
    Wire wire{};
    std::memcpy(wire.magic, "DLYCINE1", 8);
    wire.sequence = sequence;
    wire.abi = kWireAbi;
    wire.look_at_uid = s.look_at_uid;
    wire.look_at_anchor = std::uint32_t(s.look_at_anchor);
    wire.look_at_weight = float(s.look_at_weight);
    for (int i = 0; i < 3; ++i)
        wire.look_at_offset[i] = float(s.look_at_offset[std::size_t(i)]);
    wire.focus_uid = s.focus_uid;
    wire.focus_anchor = std::uint32_t(s.focus_anchor);
    wire.focus_offset = float(s.focus_offset);
    wire.focus_smoothing = float(s.focus_smoothing);
    wire.shake_preset = std::uint32_t(s.shake);
    wire.shake_intensity = float(s.shake_intensity);
    wire.shake_speed = float(s.shake_speed);
    wire.shake_seed = s.shake_seed;
    return wire;
}

std::uint32_t splitmix32(std::uint32_t value) noexcept {
    std::uint32_t z = value + 0x9E3779B9u;
    z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
    z = (z ^ (z >> 13)) * 0xC2B2AE35u;
    return z ^ (z >> 16);
}

std::uint32_t channel_salt(std::uint32_t channel, std::uint32_t octave) noexcept {
    return (channel * 3u + octave + 1u) * 0x27D4EB2Du;
}

double value_noise(double x, std::uint32_t salt, std::uint32_t seed_hash) noexcept {
    if (!std::isfinite(x) || std::abs(x) >= 4503599627370496.0)
        return 0.0;
    const double cell = std::floor(x);
    const double f = x - cell;
    const double u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    const auto index = std::int64_t(cell);
    const double a = lattice(index, salt, seed_hash);
    const double b = lattice(index + 1, salt, seed_hash);
    return a + (b - a) * u;
}

double fbm(double t, std::uint32_t channel, std::uint32_t seed, double base) noexcept {
    const std::uint32_t seed_hash = splitmix32(seed);
    double total = 0.0;
    for (std::uint32_t octave = 0; octave < 3; ++octave)
        total += kOctaveWeights[octave] * value_noise(t * base * kOctaveFreqs[octave],
                                                      channel_salt(channel, octave), seed_hash);
    return total / kOctaveNorm;
}

void sample_shake_params(const Settings& s, double t, double& out_intensity,
                         double& out_speed) noexcept {
    if (s.shake_key_count == 0 || !std::isfinite(t)) {
        out_intensity = s.shake_intensity;
        out_speed = s.shake_speed;
        return;
    }
    const std::uint32_t n = std::min<std::uint32_t>(s.shake_key_count, std::uint32_t(kMaxShakeKeys));
    if (n == 1 || t <= s.shake_keys[0].time) {
        out_intensity = s.shake_keys[0].intensity;
        out_speed = s.shake_keys[0].speed;
        return;
    }
    if (t >= s.shake_keys[n - 1].time) {
        out_intensity = s.shake_keys[n - 1].intensity;
        out_speed = s.shake_keys[n - 1].speed;
        return;
    }
    for (std::uint32_t i = 0; i + 1 < n; ++i) {
        const auto& a = s.shake_keys[i];
        const auto& b = s.shake_keys[i + 1];
        if (t <= b.time) {
            const double span = b.time - a.time;
            const double u = span > 1e-9 ? std::clamp((t - a.time) / span, 0.0, 1.0) : 0.0;
            const double smooth = u * u * (3.0 - 2.0 * u);
            out_intensity = a.intensity + (b.intensity - a.intensity) * smooth;
            out_speed = a.speed + (b.speed - a.speed) * smooth;
            return;
        }
    }
    out_intensity = s.shake_keys[n - 1].intensity;
    out_speed = s.shake_keys[n - 1].speed;
}

ShakeSample evaluate_shake_at(const Settings& s, double t) noexcept {
    if (s.shake == Shake::Off)
        return {};
    double intensity = 0.0, speed = 1.0;
    sample_shake_params(s, t, intensity, speed);
    return evaluate_shake(s.shake, intensity, speed, s.shake_seed, t);
}

ShakeSample evaluate_shake(Shake preset, double intensity, double speed, std::uint32_t seed,
                           double t) noexcept {
    ShakeSample out{};
    if (std::uint32_t(preset) >= kShakeCount || preset == Shake::Off || !(intensity > 0.0) ||
        !std::isfinite(t) || !std::isfinite(speed))
        return out;
    const Preset& p = kPresets[std::uint32_t(preset)];
    const double ts = t * speed;
    if (!std::isfinite(ts))
        return out;
    double values[6];
    for (std::uint32_t c = 0; c < 6; ++c)
        values[c] = fbm(ts, c, seed, p.base);
    if (preset == Shake::Walk) {
        const double bob = kWalkBob * std::sin(2.0 * kPi * p.base * ts);
        const double sway = kWalkSway * std::sin(kPi * p.base * ts);
        values[2] += bob;
        values[0] += sway;
        values[5] += sway;
    }
    for (std::size_t c = 0; c < 6; ++c)
        out[c] = values[c] * p.amplitude[c] * intensity;
    return out;
}

phys_shake_wire::Config physical_recipe(Shake preset) noexcept {
    phys_shake_wire::Config c{};
    c.apply_mask = phys_shake_wire::kApplyAll;
    c.match_fov = true;
    c.seed = 1;
    switch (preset) {
    case Shake::Handheld:
        c.enabled = true;
        c.physical_mode = true;
        c.amount = 1.0;
        c.sway = 0.65;
        c.hands = 0.55;
        c.breathing = 0.35;
        c.steps = 0.15;
        c.roll = 0.35;
        c.weight_kg = 2.5;
        c.momentum = 0.30;
        break;
    case Shake::Breath:
        c.enabled = true;
        c.physical_mode = true;
        c.amount = 0.8;
        c.sway = 0.35;
        c.hands = 0.12;
        c.breathing = 1.10;
        c.steps = 0.0;
        c.roll = 0.18;
        c.weight_kg = 4.5;
        c.momentum = 0.15;
        break;
    case Shake::Walk:
        c.enabled = true;
        c.physical_mode = true;
        c.amount = 0.9;
        c.sway = 0.70;
        c.hands = 0.45;
        c.breathing = 0.40;
        c.steps = 1.15;
        c.roll = 0.65;
        c.weight_kg = 2.2;
        c.momentum = 0.45;
        break;
    case Shake::Impact:
        c.enabled = true;
        c.physical_mode = true;
        c.amount = 1.6;
        c.sway = 0.90;
        c.hands = 1.35;
        c.breathing = 0.25;
        c.steps = 0.40;
        c.roll = 1.10;
        c.weight_kg = 1.2;
        c.momentum = 0.85;
        break;
    case Shake::Off:
    default:
        c.enabled = false;
        c.physical_mode = false;
        c.amount = 0.0;
        c.sway = 0.6;
        c.hands = 0.5;
        c.breathing = 0.35;
        c.steps = 0.0;
        c.roll = 0.35;
        c.weight_kg = 2.5;
        c.momentum = 0.25;
        break;
    }
    return c;
}

void PhysicalSpringFilter::step(const double raw_accel[3], double dt, double weight_kg,
                                double out_accel[3]) noexcept {
    double target[3]{0.0, 0.0, 0.0};
    if (raw_accel && std::isfinite(raw_accel[0]) && std::isfinite(raw_accel[1]) &&
        std::isfinite(raw_accel[2])) {
        target[0] = raw_accel[0];
        target[1] = raw_accel[1];
        target[2] = raw_accel[2];
    }
    if (!primed || !std::isfinite(dt) || dt < 0.0 || dt > 0.5) {
        for (int i = 0; i < 3; ++i) {
            pos[i] = target[i];
            vel[i] = 0.0;
            if (out_accel)
                out_accel[i] = target[i];
        }
        primed = true;
        return;
    }
    if (dt == 0.0) {
        if (out_accel) {
            for (int i = 0; i < 3; ++i)
                out_accel[i] = pos[i];
        }
        return;
    }

    const double w = std::isfinite(weight_kg) ? std::clamp(weight_kg, 0.2, 25.0) : 2.5;
    const double mass_ratio = w / 2.5;
    const double wn = 2.0 * kPi * (3.2 * std::pow(mass_ratio, -0.35));
    const double zeta = std::clamp(0.62 + 0.08 * mass_ratio, 0.55, 0.95);
    const double wn2 = wn * wn;
    const double damp = 2.0 * zeta * wn;

    const int substeps = std::max(1, int(std::ceil(dt * 240.0)));
    const double h = dt / double(substeps);
    for (int s = 0; s < substeps; ++s) {
        for (int c = 0; c < 3; ++c) {
            const double acc = wn2 * (target[c] - pos[c]) - damp * vel[c];
            vel[c] += acc * h;
            pos[c] += vel[c] * h;
        }
    }
    if (out_accel) {
        for (int i = 0; i < 3; ++i)
            out_accel[i] = pos[i];
    }
}

ShakeSample evaluate_physical_shake(const phys_shake_wire::Config& cfg, double t, double fov_deg,
                                    double ground_speed, const double accel_local[3]) noexcept {
    ShakeSample out{};
    if (!cfg.active() || !std::isfinite(t))
        return out;

    static constexpr double kSwayAmp[6]{1.05, 0.75, 0.65, 0.55, 0.85, 0.45};
    static constexpr double kHandsAmp[6]{0.35, 0.45, 0.35, 0.50, 0.45, 0.32};
    static constexpr double kRattleAmp[6]{1.6, 1.4, 1.8, 1.75, 1.45, 2.25};

    const double fov_clamped = std::isfinite(fov_deg) ? std::clamp(fov_deg, 5.0, 170.0) : 90.0;
    const double fov_rot_scale = cfg.match_fov ? std::tan(radians(fov_clamped) * 0.5) : 1.0;

    const double safe_weight = std::isfinite(cfg.weight_kg) ? cfg.weight_kg : 2.5;
    const double mass_ratio = std::clamp(safe_weight, 0.2, 25.0) / 2.5;
    const double freq_scale = std::pow(mass_ratio, -0.35);
    const double hf_damp = std::pow(mass_ratio, -0.45);
    const double inertia_gain = std::pow(mass_ratio, 0.40);
    const std::uint32_t seed = std::clamp(cfg.seed, 1u, 9999u);
    const double roll_scale = cfg.roll;

    // 1. Ambient handheld rig layers (sway, hands, breathing), scaled by amount.
    if (cfg.amount > 1e-6) {
        if (cfg.sway > 1e-6) {
            const double scale = cfg.amount * cfg.sway;
            const double sway_base = 0.38 * freq_scale;
            for (std::uint32_t c = 0; c < 6; ++c) {
                const double mult = (c == 5) ? roll_scale : 1.0;
                out[c] += fbm(t, c, seed, sway_base) * kSwayAmp[c] * scale * mult;
            }
        }
        if (cfg.hands > 1e-6) {
            const double scale = cfg.amount * cfg.hands * hf_damp;
            const double hands_base = 2.35 * freq_scale;
            for (std::uint32_t c = 0; c < 6; ++c) {
                const double mult = (c == 5) ? roll_scale : 1.0;
                out[c] += fbm(t, 6u + c, seed, hands_base) * kHandsAmp[c] * scale * mult;
            }
        }
        if (cfg.breathing > 1e-6) {
            const double breath_hz = 0.26 * (0.85 + 0.15 * freq_scale);
            const double phase0 =
                (double(splitmix32(seed ^ 0x42525448u)) / 4294967295.0) * 2.0 * kPi;
            const double ang = 2.0 * kPi * breath_hz * t + phase0;
            const double wave = 0.80 * std::sin(ang) + 0.20 * std::sin(2.0 * ang - 0.5);
            const double drift = 0.25 * fbm(t, 12u, seed, 0.18);
            const double b = cfg.amount * cfg.breathing;
            out[0] += b * 0.12 * drift;
            out[1] += b * 0.18 * (wave * 0.35 + drift);
            out[2] += b * 0.95 * (wave + 0.30 * drift);
            out[3] += b * 0.42 * (-wave + 0.20 * fbm(t, 15u, seed, 0.22));
            out[4] += b * 0.14 * fbm(t, 16u, seed, 0.22);
            out[5] += b * 0.16 * (0.5 * std::sin(0.5 * ang) + 0.5 * fbm(t, 17u, seed, 0.22)) *
                      roll_scale;
        }
    }

    // 2. Ground-speed footstep gait layer.
    const double gs = (std::isfinite(ground_speed) && ground_speed > 0.0) ? ground_speed : 0.0;
    if (cfg.steps > 1e-6 && gs > 1.0) {
        const double speed_norm = std::clamp(gs / 280.0, 0.0, 2.5);
        const double g = std::clamp((gs - 1.0) / 44.0, 0.0, 1.0);
        const double gate = g * g * (3.0 - 2.0 * g);
        const double amp = cfg.steps * gate * std::min(speed_norm, 2.0);
        const double step_hz =
            (1.45 + 0.55 * std::min(speed_norm, 1.8)) * (0.85 + 0.15 * freq_scale);
        const double phase = 2.0 * kPi * step_hz * t;
        const double bob = std::sin(2.0 * phase) - 0.22 * std::cos(4.0 * phase);
        const double lat = std::sin(phase);
        const double nod = std::cos(2.0 * phase);
        out[0] += amp * (0.95 * lat + 0.25 * fbm(t, 18u, seed, step_hz));
        out[1] += amp * (0.55 * std::cos(2.0 * phase) + 0.25 * fbm(t, 19u, seed, step_hz));
        out[2] += amp * (1.85 * bob + 0.20 * fbm(t, 20u, seed, step_hz));
        out[3] += amp * (0.52 * nod + 0.18 * fbm(t, 21u, seed, step_hz));
        out[4] += amp * (0.28 * lat + 0.15 * fbm(t, 22u, seed, step_hz));
        out[5] += amp * (0.72 * lat + 0.20 * fbm(t, 23u, seed, step_hz)) * roll_scale;
    }

    // 3. Momentum / inertia lag from camera-local acceleration (right, forward, up).
    if (cfg.momentum > 1e-6 && accel_local && std::isfinite(accel_local[0]) &&
        std::isfinite(accel_local[1]) && std::isfinite(accel_local[2])) {
        const double sx = std::tanh(accel_local[0] / 420.0);
        const double sy = std::tanh(accel_local[1] / 420.0);
        const double sz = std::tanh(accel_local[2] / 420.0);
        const double m = cfg.momentum * inertia_gain;
        out[0] += -m * 2.20 * sx;
        out[1] += -m * 2.60 * sy;
        out[2] += -m * 2.00 * sz;
        out[3] += m * (-2.10 * sy + 1.45 * sz);
        out[4] += m * (-1.35 * sx);
        out[5] += m * (2.40 * sx);
    }

    // 4. Discrete timeline Knock impulses (Rattle, Push, Jolt).
    const double wn_k = 2.0 * kPi * (5.2 * freq_scale);
    const std::uint32_t kcount =
        std::min<std::uint32_t>(cfg.knock_count, std::uint32_t(phys_shake_wire::kMaxKnocks));
    for (std::uint32_t i = 0; i < kcount; ++i) {
        const auto& k = cfg.knocks[i];
        const double dt = t - k.time;
        if (dt < 0.0 || dt > k.duration || !(k.strength > 0.0) || !(k.duration >= 0.05))
            continue;
        const double u = dt / k.duration;
        const double tail = 1.0 - u;
        const std::uint32_t kseed = std::clamp(k.seed, 1u, 9999u);
        const double dir_x =
            (double(splitmix32(kseed ^ 0x51A10001u)) / 4294967295.0) * 2.0 - 1.0;
        const double dir_y =
            (double(splitmix32(kseed ^ 0x51A10002u)) / 4294967295.0) * 2.0 - 1.0;
        const double dir_z =
            (double(splitmix32(kseed ^ 0x51A10003u)) / 4294967295.0) * 2.0 - 1.0;
        const double dir_roll = (dir_x >= 0.0) ? 1.0 : -1.0;

        if (k.kind == phys_shake_wire::KnockKind::Rattle) {
            const double attack = (u < 0.06) ? (u / 0.06) : 1.0;
            const double env =
                attack * std::exp(-4.2 * u) * tail * k.strength * (0.45 + 0.55 * hf_damp);
            const double rattle_hz = 12.5 * freq_scale;
            for (std::uint32_t c = 0; c < 6; ++c) {
                const double noise = fbm(dt, 24u + c, kseed, rattle_hz);
                const double ring = std::sin(
                    2.0 * kPi * (rattle_hz * (1.0 + 0.09 * double(c))) * dt + double(c) * 1.1);
                out[c] += env * kRattleAmp[c] * (0.65 * noise + 0.35 * ring);
            }
        } else if (k.kind == phys_shake_wire::KnockKind::Push) {
            const double pulse = (u / 0.18) * std::exp(1.0 - u / 0.18) * tail;
            const double rebound = std::cos(2.0 * kPi * (1.15 * freq_scale) * dt);
            const double env = pulse * (0.78 + 0.22 * rebound) * k.strength;
            out[0] += env * 4.20 * dir_x;
            out[1] += env * 3.60 * dir_y;
            out[2] += env * 2.40 * (0.45 + 0.55 * dir_z);
            out[3] += env * (2.60 * (0.55 + 0.45 * dir_z) + 0.45 * fbm(dt, 27u, kseed, 2.2));
            out[4] += env * (2.30 * dir_x + 0.35 * fbm(dt, 28u, kseed, 2.2));
            out[5] += env * (3.10 * dir_roll);
        } else if (k.kind == phys_shake_wire::KnockKind::Jolt) {
            const double snap = (u < 0.04) ? std::sin(0.5 * kPi * (u / 0.04)) : 1.0;
            const double decay = snap * std::exp(-5.8 * u) * tail * k.strength;
            const double spring = std::cos(wn_k * dt);
            out[0] += decay * (1.85 * dir_x * spring + 0.65 * fbm(dt, 24u, kseed, 9.0));
            out[1] += decay * (-2.40 * spring + 0.55 * fbm(dt, 25u, kseed, 9.0));
            out[2] += decay * (-3.20 * spring + 0.80 * fbm(dt, 26u, kseed, 9.0));
            out[3] += decay * (3.60 * spring + 0.85 * fbm(dt, 27u, kseed, 10.0));
            out[4] += decay * (2.10 * dir_x * spring + 0.70 * fbm(dt, 28u, kseed, 10.0));
            out[5] += decay * (3.80 * dir_roll * spring + 0.90 * fbm(dt, 29u, kseed, 10.0));
        }
    }

    // 5. Apply Match FOV optical scaling to rotational channels.
    out[3] *= fov_rot_scale;
    out[4] *= fov_rot_scale;
    out[5] *= fov_rot_scale;
    return out;
}

void angle_vectors(double pitch, double yaw, double roll, double forward[3], double right[3],
                   double up[3]) noexcept {
    const double sp = std::sin(radians(pitch)), cp = std::cos(radians(pitch));
    const double sy = std::sin(radians(yaw)), cy = std::cos(radians(yaw));
    const double sr = std::sin(radians(roll)), cr = std::cos(radians(roll));
    forward[0] = cp * cy;
    forward[1] = cp * sy;
    forward[2] = -sp;
    right[0] = -sr * sp * cy + cr * sy;
    right[1] = -sr * sp * sy - cr * cy;
    right[2] = -sr * cp;
    up[0] = cr * sp * cy + sr * sy;
    up[1] = cr * sp * sy - sr * cy;
    up[2] = cr * cp;
}

void apply_shake(double position[3], double angles[3], const ShakeSample& o) noexcept {
    double forward[3], right[3], up[3];
    angle_vectors(angles[0], angles[1], angles[2], forward, right, up);
    for (int i = 0; i < 3; ++i)
        position[i] = position[i] + right[i] * o[0] + forward[i] * o[1] + up[i] * o[2];
    angles[0] += o[3];
    angles[1] += o[4];
    angles[2] += o[5];
}

double wrap180(double value) noexcept {
    return value - 360.0 * std::floor((value + 180.0) / 360.0);
}

void apply_look_at(const double position[3], double angles[3], const double target[3],
                   double weight) noexcept {
    const double dx = target[0] - position[0], dy = target[1] - position[1],
                 dz = target[2] - position[2];
    const double horiz = std::hypot(dx, dy);
    if (horiz < 1e-4 && std::abs(dz) < 1e-4)
        return;
    const double aim_pitch = degrees(std::atan2(-dz, horiz));
    angles[0] = angles[0] + wrap180(aim_pitch - angles[0]) * weight;
    if (horiz >= 1e-4) {
        const double aim_yaw = degrees(std::atan2(dy, dx));
        angles[1] = angles[1] + wrap180(aim_yaw - angles[1]) * weight;
    }
}

double rack_focus_distance(const double camera[3], const double target[3],
                           double offset) noexcept {
    double sum = 0.0;
    for (int i = 0; i < 3; ++i)
        sum += (target[i] - camera[i]) * (target[i] - camera[i]);
    return std::min(kFocusMax, std::max(kFocusMin, std::sqrt(sum) + offset));
}

double RackFocusFilter::sample(double raw, double dt, double smoothing) noexcept {
    if (smoothing <= 0.0 || !primed || !std::isfinite(dt) || dt < 0.0)
        state = raw;
    else if (dt > 0.0)
        state += (raw - state) * (1.0 - std::exp(-dt / smoothing));
    primed = true;
    return state;
}

bool valid_framing_flags(std::uint32_t flags) noexcept {
    if (!(flags & kFramingExtended))
        return flags <= 1;
    constexpr std::uint32_t allowed = kFramingExtended | kGuideBits |
                                      (kAspectMask << kAspectShift) |
                                      (kOpacityMask << kOpacityShift) |
                                      (kSocialMask << kSocialShift);
    return !(flags & ~allowed) && ((flags >> kAspectShift) & kAspectMask) < kAspectPresetCount &&
           ((flags >> kOpacityShift) & kOpacityMask) <= 100 &&
           ((flags >> kSocialShift) & kSocialMask) < kSocialPresetCount;
}

FramingGuide decode_framing_flags(std::uint32_t flags) noexcept {
    FramingGuide guide;
    if (!valid_framing_flags(flags))
        return guide;
    if (!(flags & kFramingExtended)) {
        if (flags & 1u)
            guide.guides = kGuideThirds | kGuideCross;
        return guide;
    }
    guide.guides = flags & kGuideBits;
    guide.aspect = (flags >> kAspectShift) & kAspectMask;
    guide.opacity = (flags >> kOpacityShift) & kOpacityMask;
    guide.social_safe = (flags >> kSocialShift) & kSocialMask;
    return guide;
}

std::uint32_t encode_framing_flags(const FramingGuide& guide) noexcept {
    if (!guide.active())
        return 0;
    if (guide.guides == (kGuideThirds | kGuideCross) && guide.aspect == 0 &&
        guide.opacity == kOpacityDefault && guide.social_safe == 0)
        return 1;
    return kFramingExtended | (guide.guides & kGuideBits) |
           ((std::min(guide.aspect, kAspectPresetCount - 1) & kAspectMask) << kAspectShift) |
           ((std::min(guide.opacity, 100u) & kOpacityMask) << kOpacityShift) |
           ((std::min(guide.social_safe, kSocialPresetCount - 1) & kSocialMask) << kSocialShift);
}

double aspect_ratio(std::uint32_t preset) noexcept {
    return preset < kAspectPresetCount ? kAspects[preset] : 0.0;
}

Rect matte_rect(float width, float height, std::uint32_t preset) noexcept {
    Rect r{0, 0, width, height};
    if (preset == 0 || preset >= kAspectPresetCount || !(width > 0) || !(height > 0))
        return r;
    const double ratio = kAspects[preset];
    if (double(width) / double(height) > ratio) {
        const double inner = double(height) * ratio;
        r.x0 = float((double(width) - inner) * 0.5);
        r.x1 = float(double(r.x0) + inner);
    } else {
        const double inner = double(width) / ratio;
        r.y0 = float((double(height) - inner) * 0.5);
        r.y1 = float(double(r.y0) + inner);
    }
    return r;
}

}
