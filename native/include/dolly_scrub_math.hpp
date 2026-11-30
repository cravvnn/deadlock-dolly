#pragma once
// Pure scrub math shared by the rail sliders, drag fields, drag cells and the
// Scene sandbox gizmos. No ImGui here: the widgets feed mouse positions and
// modifier keys in, and the unit tests assert the exact same numbers.
//
// One modifier scheme everywhere:
//   Ctrl  = slow / fine   (sliders and fields 0.1x, gizmos and wheel 0.2x)
//   Shift = fast / coarse (fields 10x, sliders, gizmos and wheel 2.5x)
//   Alt   = snap to clean increments while dragging
// Any modifier change mid-drag re-anchors at the current value and pointer, so
// a value never jumps when a key goes down or up.
#include <algorithm>
#include <cmath>
#include <cstring>

namespace dolly::scrub {

// Slider value mapping. Log needs vmin > 0; Log1p suits ranges starting at 0.
enum class Map { Linear, Log, Log1p };

struct Mods {
    bool fine = false; // Ctrl
    bool fast = false; // Shift
    bool snap = false; // Alt
    constexpr unsigned bits() const noexcept {
        return (fine ? 1u : 0u) | (fast ? 2u : 0u) | (snap ? 4u : 0u);
    }
};
constexpr Mods FromKeys(bool ctrl, bool shift, bool alt) noexcept {
    return Mods{ctrl, shift, alt};
}

inline constexpr double kFieldFine = 0.1;   // drag field / cell, Ctrl
inline constexpr double kFieldFast = 10.0;  // drag field / cell, Shift
inline constexpr double kSliderFine = 0.1;  // slider, Ctrl
inline constexpr double kSliderFast = 2.5;  // slider, Shift
inline constexpr double kGizmoFine = 0.2;   // gizmo drag and wheel, Ctrl
inline constexpr double kGizmoFast = 2.5;   // gizmo drag and wheel, Shift
inline constexpr float kClickSlopPx = 3.0f; // press -> release travel still counted as a click
inline constexpr double kGizmoSnapMove = 16.0;
inline constexpr double kGizmoSnapAngle = 15.0;
inline constexpr double kGizmoSnapScale = 0.25;

// Ctrl wins over Shift when both are held: precision is the safer surprise.
constexpr double FieldRate(Mods m) noexcept {
    return m.fine ? kFieldFine : m.fast ? kFieldFast : 1.0;
}
constexpr double SliderRate(Mods m) noexcept {
    return m.fine ? kSliderFine : m.fast ? kSliderFast : 1.0;
}
constexpr double GizmoRate(Mods m) noexcept {
    return m.fine ? kGizmoFine : m.fast ? kGizmoFast : 1.0;
}

// ---- value <-> track position ------------------------------------------------------------
inline float ToT(float v, float vmin, float vmax, Map m) noexcept {
    float t = 0.0f;
    switch (m) {
    case Map::Log:
        t = (vmin > 0.0f && vmax > vmin)
                ? std::log(std::max(v, vmin) / vmin) / std::log(vmax / vmin)
                : 0.0f;
        break;
    case Map::Log1p:
        t = vmax > 0.0f ? std::log1p(std::max(v, 0.0f)) / std::log1p(vmax) : 0.0f;
        break;
    default:
        t = vmax > vmin ? (v - vmin) / (vmax - vmin) : 0.0f;
        break;
    }
    if (!std::isfinite(t))
        t = 0.0f;
    return std::clamp(t, 0.0f, 1.0f);
}

inline float FromT(float t, float vmin, float vmax, Map m) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (m) {
    case Map::Log:
        if (!(vmin > 0.0f && vmax > vmin))
            return vmin;
        return vmin * std::pow(vmax / vmin, t);
    case Map::Log1p:
        return std::expm1(t * std::log1p(std::max(vmax, 0.0f)));
    default:
        return vmin + (vmax - vmin) * t;
    }
}

// ---- snapping ------------------------------------------------------------------------------
// Nearest multiple of `step`; a non-positive or non-finite step leaves v alone. Never "-0".
inline double Snap(double v, double step) noexcept {
    if (!(step > 0.0) || !std::isfinite(step) || !std::isfinite(v))
        return v;
    const double s = std::round(v / step) * step;
    return s == 0.0 ? 0.0 : s;
}

// The smallest step a printf format shows: "%.2f" -> 0.01, "%.0f" -> 1, none -> 0.
inline double FormatQuantum(const char* fmt) noexcept {
    const char* dot = fmt ? std::strstr(fmt, "%.") : nullptr;
    if (!dot || dot[2] < '0' || dot[2] > '9')
        return 0.0;
    return std::pow(10.0, -double(dot[2] - '0'));
}

// Degree readouts ("%.0f\xC2\xB0") snap like angles.
inline bool AngularFormat(const char* fmt) noexcept {
    return fmt && std::strstr(fmt, "\xC2\xB0") != nullptr;
}

// Smart Alt step when a slider names none: angles 15 deg (5 deg below a 180 deg span), a
// quarter of the value's decade on Log / Log1p sliders, otherwise a clean step from the span.
// Never finer than the shown precision.
inline double AutoSnapStep(double vmin, double vmax, Map map, double value, bool angular,
                           double quantum = 0.0) noexcept {
    const double span = std::abs(vmax - vmin);
    double step;
    if (angular) {
        step = span >= 180.0 ? 15.0 : 5.0;
    } else if (map != Map::Linear) {
        const double floor_mag = map == Map::Log && vmin > 0.0 ? vmin : 1.0;
        const double mag = std::max(std::abs(value), floor_mag);
        step = std::pow(10.0, std::floor(std::log10(mag))) * 0.25;
    } else if (span <= 1.0) {
        step = 0.05;
    } else if (span <= 2.5) {
        step = 0.1;
    } else if (span <= 10.0) {
        step = 0.25;
    } else if (span <= 50.0) {
        step = 1.0;
    } else if (span <= 200.0) {
        step = 5.0;
    } else if (span <= 500.0) {
        step = 10.0;
    } else if (span <= 1000.0) {
        step = 25.0;
    } else if (span <= 2500.0) {
        step = 50.0;
    } else {
        step = 100.0;
    }
    if (!std::isfinite(step) || step <= 0.0)
        step = 1.0;
    return std::max(step, quantum);
}

// Alt step for a drag field / cell that names none: ten drag pixels' worth.
inline double FieldSnapStep(double speed) noexcept {
    const double s = std::abs(speed) * 10.0;
    return s > 0.0 && std::isfinite(s) ? s : 1.0;
}

// ---- slider scrub ---------------------------------------------------------------------------
// Unmodified, the thumb follows the pointer (the press jumps to it). With Ctrl / Shift the
// value moves relative to the press at 0.1x / 2.5x. Every modifier change re-anchors at the
// current value and pointer, so the next frame starts exactly where this one ended.
struct SliderScrub {
    float anchorX = 0.0f; // pointer x at the anchor (screen px)
    float anchorT = 0.0f; // track position at the anchor, 0..1
    unsigned mods = 0;
};

// `x` is the pointer relative to the thumb-centre travel start, `w` the travel width.
inline SliderScrub SliderBegin(float x, float w, float currentT, Mods m) noexcept {
    SliderScrub s;
    s.anchorX = x;
    s.mods = m.bits();
    s.anchorT = (m.fine || m.fast) ? currentT : std::clamp(x / std::max(1.0f, w), 0.0f, 1.0f);
    return s;
}

inline float SliderUpdate(SliderScrub& s, float x, float w, float currentT, Mods m) noexcept {
    if (m.bits() != s.mods) {
        s.mods = m.bits();
        s.anchorX = x;
        s.anchorT = currentT;
    }
    const float t = s.anchorT + (x - s.anchorX) / std::max(1.0f, w) * float(SliderRate(m));
    return std::clamp(t, 0.0f, 1.0f);
}

// Track position -> value: Alt snaps to `snapStep` (0 picks AutoSnapStep), otherwise the value
// rounds to the shown precision. Always inside vmin .. vmax.
inline float SliderValue(float t, float vmin, float vmax, Map map, Mods m, double snapStep,
                         const char* fmt) noexcept {
    double v = FromT(t, vmin, vmax, map);
    const double q = FormatQuantum(fmt);
    if (m.snap) {
        const double step = snapStep > 0.0
                                ? snapStep
                                : AutoSnapStep(vmin, vmax, map, v, AngularFormat(fmt), q);
        v = Snap(v, step);
    } else if (q > 0.0) {
        v = Snap(v, q);
    }
    return std::clamp(float(v), vmin, vmax);
}

// ---- drag field / cell scrub --------------------------------------------------------------
struct FieldScrub {
    double start = 0.0; // value at the anchor
    double accum = 0.0; // drag travel since the anchor, in value units
    unsigned mods = 0;
};

inline FieldScrub FieldBegin(double value, Mods m) noexcept {
    return FieldScrub{value, 0.0, m.bits()};
}

// One frame of horizontal travel `dx` (px). Returns the unrounded / snapped value; the caller
// rounds to its format and clamps.
inline double FieldUpdate(FieldScrub& s, double current, double dx, double speed, Mods m,
                          double snapStep) noexcept {
    if (m.bits() != s.mods) {
        s.mods = m.bits();
        s.start = current;
        s.accum = 0.0;
    }
    s.accum += dx * speed * FieldRate(m);
    const double raw = s.start + s.accum;
    return m.snap ? Snap(raw, snapStep > 0.0 ? snapStep : FieldSnapStep(speed)) : raw;
}

// A press that ends within kClickSlopPx of where it started is a click (opens typing).
constexpr bool IsClick(float maxDragDistanceSqr) noexcept {
    return maxDragDistanceSqr < kClickSlopPx * kClickSlopPx;
}

// ---- gizmo helpers ------------------------------------------------------------------------
// Alt scale snap: quarter steps, never below one quarter, then the scale limits.
inline double GizmoSnapScale(double scale, double minScale, double maxScale) noexcept {
    if (!std::isfinite(scale))
        return scale;
    const double s = std::max(kGizmoSnapScale, Snap(scale, kGizmoSnapScale));
    return std::clamp(s, minScale, maxScale);
}

} // namespace dolly::scrub
