#pragma once
// Optical DOF (W3-2: Pre-Tonemap 5-Stage "True Lens Fill" Optical DOF) wire contract.
//
// Seqlocked 96-byte block DLYODOF1 placed in the additive DLYCON01 16 KiB tail
// immediately after DLYPFX03 (offset 2,327,456). Legacy DLYDOF01 remains untouched
// at its original offset.
//
// Deliberately outside `namespace dolly` to avoid bridge_win.cpp anonymous
// namespace ambiguity under MSVC.

#include "dolly_post_fx_wire.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

namespace optical_dof {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'O', 'D', 'O', 'F', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kWireOffset = ::post_fx::kOpticsOffset + sizeof(::post_fx::OpticsWire);

inline constexpr std::uint32_t kFlagEnabled = 1u << 0;
inline constexpr std::uint32_t kFlagRackLink = 1u << 1;
inline constexpr std::uint32_t kFlagCatseye = 1u << 2;
inline constexpr std::uint32_t kFlagAutoFocusLock = 1u << 3;
inline constexpr std::uint32_t kFlagMask = 0xFu;

inline constexpr std::uint32_t kQualityDraft = 0;
inline constexpr std::uint32_t kQualityBalanced = 1;
inline constexpr std::uint32_t kQualityCinema = 2;
inline constexpr std::uint32_t kQualityCount = 3;

inline constexpr float kMinFstop = 1.2f, kMaxFstop = 22.0f, kDefFstop = 2.8f;
inline constexpr float kMinFocalMm = 14.0f, kMaxFocalMm = 200.0f, kDefFocalMm = 50.0f;
inline constexpr float kMinFocusDist = 10.0f, kMaxFocusDist = 5000.0f, kDefFocusDist = 320.0f;
inline constexpr float kMinSensorMm = 12.0f, kMaxSensorMm = 70.0f, kDefSensorMm = 36.0f;
inline constexpr float kMinMaxCocPx = 2.0f, kMaxMaxCocPx = 64.0f, kDefMaxCocPx = 24.0f;
inline constexpr float kMinBladeRot = 0.0f, kMaxBladeRot = 360.0f, kDefBladeRot = 0.0f;
inline constexpr float kMinAnamorphic = 0.5f, kMaxAnamorphic = 2.0f, kDefAnamorphic = 1.0f;
inline constexpr float kMinCatseye = 0.0f, kMaxCatseye = 1.0f, kDefCatseye = 0.35f;
inline constexpr float kMinHighlightBoost = 0.0f, kMaxHighlightBoost = 4.0f, kDefHighlightBoost = 1.0f;
inline constexpr float kMinBokehThresh = 0.5f, kMaxBokehThresh = 10.0f, kDefBokehThresh = 1.5f;
inline constexpr float kMinBias = 0.0f, kMaxBias = 2.0f, kDefBias = 1.0f;
inline constexpr float kMinPullPush = 0.0f, kMaxPullPush = 1.0f, kDefPullPush = 0.85f;
inline constexpr std::uint32_t kDefBlades = 7;

#pragma pack(push, 1)
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t blades;
    float aperture_fstop;
    float focal_length_mm;
    float focus_distance;
    float sensor_width_mm;
    float max_coc_px;
    float blade_rotation;
    float anamorphic_squeeze;
    float catseye_strength;
    float bokeh_highlight_boost;
    float bokeh_threshold;
    float near_bias;
    float far_bias;
    float pull_push_strength;
    float reserved_f0;
    float reserved_f1;
    std::uint32_t quality;
    std::uint32_t pad[2];
};
#pragma pack(pop)

static_assert(sizeof(Wire) == 96, "Python <8s4I15f3I Optical DOF wire layout must match");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked block layout");
static_assert(offsetof(Wire, aperture_fstop) == 24, "Optical DOF float offset must match");
static_assert(offsetof(Wire, quality) == 84, "Optical DOF quality offset must match");
static_assert(kWireOffset == 2327456, "DLYODOF1 offset matches dolly/optical_dof.py WIRE_OFFSET");
static_assert(kWireOffset + sizeof(Wire) <= dolly::kMappingBytes,
              "DLYODOF1 fits inside the DLYCON01 16 KiB tail");

struct Settings {
    std::uint32_t flags = kFlagRackLink | kFlagCatseye;
    std::uint32_t blades = kDefBlades;
    float aperture_fstop = kDefFstop;
    float focal_length_mm = kDefFocalMm;
    float focus_distance = kDefFocusDist;
    float sensor_width_mm = kDefSensorMm;
    float max_coc_px = kDefMaxCocPx;
    float blade_rotation = kDefBladeRot;
    float anamorphic_squeeze = kDefAnamorphic;
    float catseye_strength = kDefCatseye;
    float bokeh_highlight_boost = kDefHighlightBoost;
    float bokeh_threshold = kDefBokehThresh;
    float near_bias = kDefBias;
    float far_bias = kDefBias;
    float pull_push_strength = kDefPullPush;
    std::uint32_t quality = kQualityBalanced;

    bool enabled() const noexcept { return (flags & kFlagEnabled) != 0; }
    bool rack_link() const noexcept { return (flags & kFlagRackLink) != 0; }
    bool catseye_enabled() const noexcept { return (flags & kFlagCatseye) != 0; }
    bool autofocus_lock() const noexcept { return (flags & kFlagAutoFocusLock) != 0; }
};

inline float clamp_f(float v, float lo, float hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline std::uint32_t clamp_blades(std::uint32_t b) noexcept {
    if (b == 0)
        return 0;
    if (b < 5)
        return 5;
    if (b > 9)
        return 9;
    return b;
}

inline std::optional<Settings> decode(const Wire& w) noexcept {
    if (std::memcmp(w.magic, kWireMagic, sizeof(w.magic)) != 0 || w.abi != kWireAbi ||
        (w.flags & ~kFlagMask) != 0 || w.quality >= kQualityCount)
        return std::nullopt;
    const float vals[] = {
        w.aperture_fstop, w.focal_length_mm, w.focus_distance, w.sensor_width_mm,
        w.max_coc_px, w.blade_rotation, w.anamorphic_squeeze, w.catseye_strength,
        w.bokeh_highlight_boost, w.bokeh_threshold, w.near_bias, w.far_bias,
        w.pull_push_strength,
    };
    for (float f : vals) {
        if (!std::isfinite(f))
            return std::nullopt;
    }
    Settings s;
    s.flags = w.flags & kFlagMask;
    s.blades = clamp_blades(w.blades);
    s.aperture_fstop = clamp_f(w.aperture_fstop, kMinFstop, kMaxFstop);
    s.focal_length_mm = clamp_f(w.focal_length_mm, kMinFocalMm, kMaxFocalMm);
    s.focus_distance = clamp_f(w.focus_distance, kMinFocusDist, kMaxFocusDist);
    s.sensor_width_mm = clamp_f(w.sensor_width_mm, kMinSensorMm, kMaxSensorMm);
    s.max_coc_px = clamp_f(w.max_coc_px, kMinMaxCocPx, kMaxMaxCocPx);
    s.blade_rotation = clamp_f(w.blade_rotation, kMinBladeRot, kMaxBladeRot);
    s.anamorphic_squeeze = clamp_f(w.anamorphic_squeeze, kMinAnamorphic, kMaxAnamorphic);
    s.catseye_strength = clamp_f(w.catseye_strength, kMinCatseye, kMaxCatseye);
    s.bokeh_highlight_boost = clamp_f(w.bokeh_highlight_boost, kMinHighlightBoost, kMaxHighlightBoost);
    s.bokeh_threshold = clamp_f(w.bokeh_threshold, kMinBokehThresh, kMaxBokehThresh);
    s.near_bias = clamp_f(w.near_bias, kMinBias, kMaxBias);
    s.far_bias = clamp_f(w.far_bias, kMinBias, kMaxBias);
    s.pull_push_strength = clamp_f(w.pull_push_strength, kMinPullPush, kMaxPullPush);
    s.quality = w.quality;
    return s;
}

// Keyframed Optical DOF wire block (DLYODKF1): seqlocked 920-byte block placed at
// offset 2,329,216 (immediately after DLYDXR01, strictly inside the DLYCON01 16 KiB
// tail -> zero SHM growth). Animates focus_distance, aperture_fstop, focal_length_mm,
// and max_coc_px across Replay, Stage, Play cinematic, and fixed-step export.
inline constexpr char kKeyframesWireMagic[8] = {'D', 'L', 'Y', 'O', 'D', 'K', 'F', '1'};
inline constexpr std::uint32_t kKeyframesWireAbi = 1;
inline constexpr std::size_t kKeyframesWireOffset = dolly::kEditorStageConstraintsOffset + 14976;
inline constexpr std::uint32_t kMaxKeyframes = 32;

inline constexpr std::uint32_t kEaseSmooth = 0;
inline constexpr std::uint32_t kEaseLinear = 1;
inline constexpr std::uint32_t kEaseIn = 2;
inline constexpr std::uint32_t kEaseOut = 3;
inline constexpr std::uint32_t kEaseHold = 4;
inline constexpr std::uint32_t kEaseCount = 5;
inline constexpr float kKeyframeTimeTol = 0.04f;

#pragma pack(push, 1)
struct KeyframeRow {
    float time_s;
    float focus_distance;
    float aperture_fstop;
    float focal_length_mm;
    float max_coc_px;
    std::uint32_t easing;
    std::uint32_t reserved;
};

struct KeyframesWire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t count;
    KeyframeRow rows[kMaxKeyframes];
};
#pragma pack(pop)

static_assert(sizeof(KeyframeRow) == 28, "Python <5f2I Optical DOF keyframe row must match");
static_assert(sizeof(KeyframesWire) == 920, "Python DLYODKF1 wire block must be 920 bytes");
static_assert(offsetof(KeyframesWire, sequence) == 8, "Seqlocked block layout");
static_assert(offsetof(KeyframesWire, rows) == 24, "DLYODKF1 header size must match");
static_assert(kKeyframesWireOffset == 2329216,
              "DLYODKF1 offset matches dolly/optical_dof.py KEYFRAMES_WIRE_OFFSET");
static_assert(kKeyframesWireOffset + sizeof(KeyframesWire) <=
                  dolly::kEditorStageConstraintsOffset + dolly::kEditorStageConstraintsPageBytes,
              "DLYODKF1 fits strictly inside the DLYCON01 16 KiB tail");

struct Keyframe {
    float time_s = 0.0f;
    float focus_distance = kDefFocusDist;
    float aperture_fstop = kDefFstop;
    float focal_length_mm = kDefFocalMm;
    float max_coc_px = kDefMaxCocPx;
    std::uint32_t easing = kEaseSmooth;
};

struct KeyframeTrack {
    std::uint32_t count = 0;
    Keyframe keys[kMaxKeyframes]{};
};

inline float ease_weight(float u, std::uint32_t easing) noexcept {
    const float t = clamp_f(u, 0.0f, 1.0f);
    switch (easing) {
    case kEaseLinear:
        return t;
    case kEaseIn:
        return t * t * t;
    case kEaseOut: {
        const float inv = 1.0f - t;
        return 1.0f - inv * inv * inv;
    }
    case kEaseHold:
        return 0.0f;
    case kEaseSmooth:
    default:
        return t * t * (3.0f - 2.0f * t);
    }
}

inline std::optional<KeyframeTrack> decode_keyframes(const KeyframesWire& w) noexcept {
    if (std::memcmp(w.magic, kKeyframesWireMagic, sizeof(w.magic)) != 0 ||
        w.abi != kKeyframesWireAbi || w.count > kMaxKeyframes)
        return std::nullopt;
    KeyframeTrack track{};
    track.count = w.count;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const auto& r = w.rows[i];
        if (!std::isfinite(r.time_s) || !std::isfinite(r.focus_distance) ||
            !std::isfinite(r.aperture_fstop) || !std::isfinite(r.focal_length_mm) ||
            !std::isfinite(r.max_coc_px) || r.easing >= kEaseCount)
            return std::nullopt;
        Keyframe k{};
        k.time_s = clamp_f(r.time_s, 0.0f, 86400.0f);
        k.focus_distance = clamp_f(r.focus_distance, kMinFocusDist, kMaxFocusDist);
        k.aperture_fstop = clamp_f(r.aperture_fstop, kMinFstop, kMaxFstop);
        k.focal_length_mm = clamp_f(r.focal_length_mm, kMinFocalMm, kMaxFocalMm);
        k.max_coc_px = clamp_f(r.max_coc_px, kMinMaxCocPx, kMaxMaxCocPx);
        k.easing = r.easing;
        track.keys[i] = k;
    }
    // Keep track strictly sorted ascending by time_s (insertion sort, N <= 32).
    for (std::uint32_t i = 1; i < track.count; ++i) {
        const Keyframe cur = track.keys[i];
        std::uint32_t j = i;
        while (j > 0 && track.keys[j - 1].time_s > cur.time_s) {
            track.keys[j] = track.keys[j - 1];
            --j;
        }
        track.keys[j] = cur;
    }
    return track;
}

inline KeyframesWire encode_keyframes(const KeyframeTrack& track,
                                      std::uint32_t sequence) noexcept {
    KeyframesWire w{};
    std::memcpy(w.magic, kKeyframesWireMagic, sizeof(w.magic));
    w.sequence = sequence;
    w.abi = kKeyframesWireAbi;
    w.flags = 0;
    const std::uint32_t n = track.count <= kMaxKeyframes ? track.count : kMaxKeyframes;
    w.count = n;
    for (std::uint32_t i = 0; i < n; ++i) {
        const auto& k = track.keys[i];
        w.rows[i].time_s = clamp_f(k.time_s, 0.0f, 86400.0f);
        w.rows[i].focus_distance = clamp_f(k.focus_distance, kMinFocusDist, kMaxFocusDist);
        w.rows[i].aperture_fstop = clamp_f(k.aperture_fstop, kMinFstop, kMaxFstop);
        w.rows[i].focal_length_mm = clamp_f(k.focal_length_mm, kMinFocalMm, kMaxFocalMm);
        w.rows[i].max_coc_px = clamp_f(k.max_coc_px, kMinMaxCocPx, kMaxMaxCocPx);
        w.rows[i].easing = k.easing < kEaseCount ? k.easing : kEaseSmooth;
        w.rows[i].reserved = 0;
    }
    return w;
}

inline Settings evaluate_at(const Settings& base, const KeyframeTrack& track,
                            double time_s) noexcept {
    if (track.count == 0)
        return base;
    Settings out = base;
    const float t = std::isfinite(time_s) ? clamp_f(static_cast<float>(time_s), 0.0f, 86400.0f)
                                          : 0.0f;
    if (track.count == 1 || t <= track.keys[0].time_s) {
        const auto& k0 = track.keys[0];
        out.focus_distance = k0.focus_distance;
        out.aperture_fstop = k0.aperture_fstop;
        out.focal_length_mm = k0.focal_length_mm;
        out.max_coc_px = k0.max_coc_px;
        return out;
    }
    const auto& kn = track.keys[track.count - 1];
    if (t >= kn.time_s) {
        out.focus_distance = kn.focus_distance;
        out.aperture_fstop = kn.aperture_fstop;
        out.focal_length_mm = kn.focal_length_mm;
        out.max_coc_px = kn.max_coc_px;
        return out;
    }
    for (std::uint32_t i = 0; i + 1 < track.count; ++i) {
        const auto& a = track.keys[i];
        const auto& b = track.keys[i + 1];
        if (a.time_s <= t && t <= b.time_s) {
            const float span = b.time_s - a.time_s;
            if (span <= 1e-6f || a.easing == kEaseHold) {
                out.focus_distance = a.focus_distance;
                out.aperture_fstop = a.aperture_fstop;
                out.focal_length_mm = a.focal_length_mm;
                out.max_coc_px = a.max_coc_px;
                return out;
            }
            const float w = ease_weight((t - a.time_s) / span, a.easing);
            const double la = std::log(double(a.focus_distance < kMinFocusDist ? kMinFocusDist
                                                                               : a.focus_distance));
            const double lb = std::log(double(b.focus_distance < kMinFocusDist ? kMinFocusDist
                                                                               : b.focus_distance));
            const float focus = static_cast<float>(std::exp(la * (1.0 - double(w)) + lb * double(w)));
            out.focus_distance = clamp_f(focus, kMinFocusDist, kMaxFocusDist);
            out.aperture_fstop =
                clamp_f(a.aperture_fstop + (b.aperture_fstop - a.aperture_fstop) * w, kMinFstop,
                        kMaxFstop);
            out.focal_length_mm =
                clamp_f(a.focal_length_mm + (b.focal_length_mm - a.focal_length_mm) * w,
                        kMinFocalMm, kMaxFocalMm);
            out.max_coc_px = clamp_f(a.max_coc_px + (b.max_coc_px - a.max_coc_px) * w,
                                     kMinMaxCocPx, kMaxMaxCocPx);
            return out;
        }
    }
    return out;
}

inline int find_key_near(const KeyframeTrack& track, double time_s,
                         double tol = 0.045) noexcept {
    if (track.count == 0 || !std::isfinite(time_s))
        return -1;
    int best = -1;
    double best_d = tol;
    for (std::uint32_t i = 0; i < track.count; ++i) {
        const double d = std::fabs(double(track.keys[i].time_s) - time_s);
        if (d <= best_d) {
            best_d = d;
            best = int(i);
        }
    }
    return best;
}

}  // namespace optical_dof
