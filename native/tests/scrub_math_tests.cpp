// Slider / drag field / gizmo scrub math: value mapping, modifier rates, snapping, click-vs-drag and the zero-jump
// re-anchoring on modifier changes. Pure functions, no ImGui.
#include "dolly_object_picker.hpp"
#include "dolly_scrub_math.hpp"
#include <cmath>
#include <cstdio>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace dolly;
using scrub::Map;
using scrub::Mods;

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
bool near(double a, double b, double eps = 1e-4) {
    return std::abs(a - b) <= eps;
}
constexpr Mods kNone{};
constexpr Mods kCtrl{true, false, false};
constexpr Mods kShift{false, true, false};
constexpr Mods kAlt{false, false, true};

void mapping() {
    struct Range {
        float lo, hi;
        Map map;
    };
    const Range ranges[] = {{1, 10000, Map::Log},      {16, 16384, Map::Log},
                            {0.05f, 20, Map::Log},     {0, 10000, Map::Log1p},
                            {0, 100, Map::Log1p},      {0, 900, Map::Log1p},
                            {-4096, 4096, Map::Linear}};
    for (const auto& r : ranges) {
        float previous = -1.0f;
        for (int i = 0; i <= 200; ++i) {
            const float t = float(i) / 200.0f;
            const float v = scrub::FromT(t, r.lo, r.hi, r.map);
            require(v >= r.lo - 1e-3f * std::abs(r.lo) - 1e-6f && v <= r.hi * 1.0001f + 1e-6f,
                    "FromT left the slider range");
            require(v > previous || i == 0, "FromT is not strictly increasing");
            previous = v;
            const float back = scrub::ToT(v, r.lo, r.hi, r.map);
            require(near(back, t, 2e-5), "ToT(FromT(t)) does not round-trip");
        }
        require(near(scrub::FromT(0, r.lo, r.hi, r.map), r.lo, 1e-4 * std::max(1.f, r.hi)),
                "t = 0 is not the minimum");
        require(near(scrub::FromT(1, r.lo, r.hi, r.map), r.hi, 1e-3 * std::max(1.f, r.hi)),
                "t = 1 is not the maximum");
        require(scrub::ToT(r.lo - 50, r.lo, r.hi, r.map) == 0.0f &&
                    scrub::ToT(r.hi * 2 + 50, r.lo, r.hi, r.map) == 1.0f,
                "ToT does not clamp out-of-range values");
    }
    // Log spends the low end of the track on the low decades: 1 .. 10000 puts 100 at the middle.
    require(near(scrub::ToT(100, 1, 10000, Map::Log), 0.5f), "Log midpoint is not the geometric mean");
    require(scrub::ToT(10, 0, 10000, Map::Log1p) > 0.25f,
            "Log1p gives the low end too little of the track");
    require(scrub::ToT(10, 0, 10000, Map::Linear) < 0.002f, "Linear sanity");
    // Degenerate ranges never produce NaN.
    require(scrub::ToT(5, 0, 10, Map::Log) == 0.0f, "Log with vmin 0 must not produce NaN");
    require(scrub::FromT(0.5f, 0, 10, Map::Log) == 0.0f, "Log with vmin 0 must not produce NaN");
    require(scrub::ToT(std::numeric_limits<float>::quiet_NaN(), 0, 1, Map::Linear) == 0.0f,
            "NaN value must map to the track start");
}

void rates() {
    require(scrub::FieldRate(kNone) == 1.0 && scrub::FieldRate(kCtrl) == 0.1 &&
                scrub::FieldRate(kShift) == 10.0,
            "Field rates: Ctrl 0.1x, Shift 10x");
    require(scrub::SliderRate(kNone) == 1.0 && scrub::SliderRate(kCtrl) == 0.1 &&
                scrub::SliderRate(kShift) == 2.5,
            "Slider rates: Ctrl 0.1x, Shift 2.5x");
    require(scrub::GizmoRate(kNone) == 1.0 && scrub::GizmoRate(kCtrl) == 0.2 &&
                scrub::GizmoRate(kShift) == 2.5,
            "Gizmo rates: Ctrl 0.2x, Shift 2.5x");
    require(scrub::GizmoRate(Mods{true, true, false}) == 0.2,
            "Ctrl wins over Shift when both are held");
    require(scrub::FieldRate(kAlt) == 1.0 && scrub::SliderRate(kAlt) == 1.0,
            "Alt snaps without changing the pace");
    require(kGizmoFineScale == scrub::kGizmoFine && kGizmoFastScale == scrub::kGizmoFast,
            "Object picker gizmo scales match the scrub keys");
    require(scrub::FromKeys(true, false, true).bits() == 5u, "Modifier bits");
}

void snapping() {
    require(scrub::Snap(23.0, 16.0) == 16.0 && scrub::Snap(25.0, 16.0) == 32.0, "16 u snap");
    require(scrub::Snap(-7.4, 15.0) == 0.0 && !std::signbit(scrub::Snap(-7.4, 15.0)),
            "Snap never yields -0");
    require(scrub::Snap(3.3, 0.0) == 3.3 && scrub::Snap(3.3, -1.0) == 3.3,
            "A disabled snap leaves the value alone");
    require(near(scrub::FormatQuantum("%.2f"), 0.01) && scrub::FormatQuantum("%.0f u") == 1.0 &&
                scrub::FormatQuantum("%d") == 0.0 && scrub::FormatQuantum(nullptr) == 0.0,
            "Format precision");
    require(scrub::AngularFormat("%.0f\xC2\xB0") && !scrub::AngularFormat("%.2f"), "Degree formats");
    // Smart steps.
    require(scrub::AutoSnapStep(-180, 180, Map::Linear, 0, true) == 15.0, "-180..180 deg snaps 15");
    require(scrub::AutoSnapStep(0, 360, Map::Linear, 0, true) == 15.0, "0..360 deg snaps 15");
    require(scrub::AutoSnapStep(-90, 90, Map::Linear, 0, true) == 15.0, "Pitch snaps 15");
    require(scrub::AutoSnapStep(0, 89, Map::Linear, 0, true) == 5.0, "Cones snap 5");
    require(scrub::AutoSnapStep(0, 1, Map::Linear, 0, false) == 0.05, "0..1 snaps 0.05");
    require(scrub::AutoSnapStep(0, 2, Map::Linear, 0, false) == 0.1, "0..2 snaps 0.1");
    require(scrub::AutoSnapStep(0, 10, Map::Linear, 0, false) == 0.25, "0..10 snaps 0.25");
    require(scrub::AutoSnapStep(-150, 150, Map::Linear, 0, false) == 10.0, "+-150 snaps 10");
    require(scrub::AutoSnapStep(-4096, 4096, Map::Linear, 0, false) == 100.0, "Wide spans snap 100");
    require(scrub::AutoSnapStep(0.05, 20, Map::Log, 1.25, false) == 0.25, "Scale near 1 snaps 0.25");
    require(scrub::AutoSnapStep(16, 16384, Map::Log, 220, false) == 25.0,
            "Log steps follow the value's decade");
    require(scrub::AutoSnapStep(0, 10, Map::Linear, 0, false, 1.0) == 1.0,
            "A step is never finer than the shown precision");
    require(scrub::FieldSnapStep(0.25) == 2.5 && scrub::FieldSnapStep(1) == 10 &&
                near(scrub::FieldSnapStep(0.01), 0.1, 1e-12),
            "Field snap is ten drag pixels");
    // Gizmo scale snap: quarter steps, never below a quarter, inside the limits.
    require(scrub::GizmoSnapScale(1.37, 0.05, 20) == 1.25, "Scale snaps to 0.25");
    require(scrub::GizmoSnapScale(0.06, 0.05, 20) == 0.25, "Scale snap never reaches 0");
    require(scrub::GizmoSnapScale(30, 0.05, 20) == 20, "Scale snap stays inside the limits");
}

void slider_scrub() {
    const float w = 400.0f;
    // Unmodified: the press jumps to the pointer and the thumb follows it 1:1.
    {
        auto s = scrub::SliderBegin(100, w, 0.9f, kNone);
        require(near(scrub::SliderUpdate(s, 100, w, 0.9f, kNone), 0.25f), "Press jumps to pointer");
        require(near(scrub::SliderUpdate(s, 300, w, 0.25f, kNone), 0.75f), "Thumb follows pointer");
        require(scrub::SliderUpdate(s, 900, w, 0.75f, kNone) == 1.0f, "Clamped at the end");
    }
    // Ctrl press: no jump, then 0.1x relative travel.
    {
        auto s = scrub::SliderBegin(100, w, 0.6f, kCtrl);
        require(near(scrub::SliderUpdate(s, 100, w, 0.6f, kCtrl), 0.6f),
                "Ctrl+press must not jump to the pointer");
        require(near(scrub::SliderUpdate(s, 300, w, 0.6f, kCtrl), 0.6f + 0.05f),
                "Ctrl moves 0.1x of the pointer");
    }
    // Shift: 2.5x relative.
    {
        auto s = scrub::SliderBegin(100, w, 0.2f, kShift);
        require(near(scrub::SliderUpdate(s, 140, w, 0.2f, kShift), 0.2f + 0.25f),
                "Shift moves 2.5x of the pointer");
    }
    // Zero-jump: every modifier transition mid-drag continues exactly from the current value.
    {
        float t = 0.0f;
        auto s = scrub::SliderBegin(50, w, 0.0f, kNone);
        t = scrub::SliderUpdate(s, 50, w, t, kNone);
        t = scrub::SliderUpdate(s, 210, w, t, kNone); // 0.525
        const Mods sequence[] = {kCtrl, kNone, kShift, kCtrl, kAlt, kNone, Mods{true, true, true}};
        float x = 210;
        for (const Mods& m : sequence) {
            const float before = t;
            t = scrub::SliderUpdate(s, x, w, t, m);
            require(near(t, before, 1e-6), "A modifier change mid-drag moved the slider");
            x += 20;
            const float moved = scrub::SliderUpdate(s, x, w, t, m);
            require(near(moved - t, 20.0f / w * float(scrub::SliderRate(m)), 1e-5),
                    "After re-anchoring the slider moves at the new rate");
            t = moved;
        }
    }
    // Value pipeline: rounding to the format, Alt snap, clamping, log mapping.
    require(scrub::SliderValue(0.5f, 0, 10, Map::Linear, kNone, 0, "%.0f") == 5.0f, "Rounded value");
    require(near(scrub::SliderValue(0.333f, 0, 1, Map::Linear, kNone, 0, "%.2f"), 0.33f),
            "Two decimals");
    require(scrub::SliderValue(0.53f, -180, 180, Map::Linear, kAlt, 0, "%.0f\xC2\xB0") == 15.0f,
            "Alt snaps angles to 15 deg");
    require(scrub::SliderValue(0.51f, -4096, 4096, Map::Linear, kAlt, 16, "%.1f") ==
                float(scrub::Snap(-4096 + 8192 * 0.51, 16)),
            "Alt snaps world positions to the explicit 16 u step");
    require(scrub::SliderValue(1.0f, 0, 89, Map::Linear, kAlt, 0, "%.1f\xC2\xB0") == 89.0f,
            "Snapping never leaves the range");
    require(scrub::SliderValue(0.5f, 1, 10000, Map::Log, kNone, 0, "%.0f") == 100.0f,
            "Log slider midpoint");
    // Zero-jump with Alt release: re-anchor at the snapped value keeps the snapped value.
    {
        const float lo = -180, hi = 180;
        auto s = scrub::SliderBegin(200, w, 0.5f, kAlt);
        float t = scrub::SliderUpdate(s, 203, w, 0.5f, kAlt);
        float v = scrub::SliderValue(t, lo, hi, Map::Linear, kAlt, 0, "%.0f\xC2\xB0");
        require(v == 0.0f, "Alt drag holds on the snapped step");
        t = scrub::SliderUpdate(s, 203, w, scrub::ToT(v, lo, hi, Map::Linear), kNone);
        v = scrub::SliderValue(t, lo, hi, Map::Linear, kNone, 0, "%.0f\xC2\xB0");
        require(v == 0.0f, "Releasing Alt mid-drag jumped off the snapped value");
    }
}

void field_scrub() {
    auto s = scrub::FieldBegin(100.0, kNone);
    double v = 100.0;
    v = scrub::FieldUpdate(s, v, 10, 1.0, kNone, 0);
    require(near(v, 110), "1 px = speed");
    v = scrub::FieldUpdate(s, v, 10, 1.0, kCtrl, 0);
    require(near(v, 111), "Ctrl is 0.1x");
    v = scrub::FieldUpdate(s, v, 10, 1.0, kShift, 0);
    require(near(v, 211), "Shift is 10x");
    // Zero-jump: a transition frame with no travel keeps the value.
    const Mods sequence[] = {kNone, kCtrl, kAlt, kShift, kNone};
    for (const Mods& m : sequence) {
        const double before = v;
        const double after = scrub::FieldUpdate(s, v, 0, 1.0, m, 0);
        require(m.snap ? near(after, scrub::Snap(before, 10)) : near(after, before),
                "A modifier change moved the field without travel");
        v = after;
    }
    // Alt snaps to the field step (speed x 10 by default, or an explicit one).
    auto a = scrub::FieldBegin(0.0, kAlt);
    require(near(scrub::FieldUpdate(a, 0, 7, 1.0, kAlt, 0), 10), "Alt snaps to speed x 10");
    auto b = scrub::FieldBegin(0.0, kAlt);
    require(near(scrub::FieldUpdate(b, 0, 40, 0.25, kAlt, 15), 15), "Alt snaps bank to 15 deg");
    // Click vs drag: under 3 px of travel is a click.
    require(scrub::IsClick(0) && scrub::IsClick(2.9f * 2.9f), "Small travel is a click");
    require(!scrub::IsClick(9.0f) && !scrub::IsClick(100.0f), "3 px or more is a drag");
}

void gizmo_wheel() {
    // The wheel step times the modifier rate, Alt rounds it to the 16 u grid.
    require(near(object_wheel_step_scaled(380, 1.0, false), 38), "Wheel base step");
    require(near(object_wheel_step_scaled(380, scrub::GizmoRate(kCtrl), false), 38 * 0.2),
            "Ctrl wheel is 0.2x");
    require(near(object_wheel_step_scaled(380, scrub::GizmoRate(kShift), false), 38 * 2.5),
            "Shift wheel is 2.5x");
    require(near(object_wheel_step_scaled(380, scrub::GizmoRate(kShift), true), 96),
            "Alt rounds the fast step to the grid");
    require(near(object_wheel_step_scaled(380, scrub::GizmoRate(kCtrl), true), 16),
            "Alt fine step is one grid cell");
    require(near(object_wheel_step_scaled(380, std::numeric_limits<double>::quiet_NaN(), false), 38),
            "A broken rate counts as 1");
    require(near(object_wheel_step(380, true, false), object_wheel_step_scaled(380, 0.2, false)),
            "The bool wrapper matches the scaled step");
    std::array<double, 3> camera{0, 0, 0}, held{380, 0, 0};
    require(object_push_pull_scaled(camera, held, 1, scrub::GizmoRate(kShift), false, 1.0e6),
            "Fast push applies");
    require(near(held[0], 380 + 95), "Shift push is 2.5x");
    held = {380, 0, 0};
    require(object_push_pull_scaled(camera, held, 1, 1.0, true, 1.0e6), "Snapped push applies");
    require(near(held[0], 380 + 32), "Alt push snaps the step");
    require(near(object_place_distance_step_scaled(600, 1, scrub::GizmoRate(kShift), false), 750),
            "Shift tile-drag distance is 2.5x");
    require(near(object_place_distance_step_scaled(600, 1, 1.0, true), 664),
            "Alt tile-drag distance step snaps to 16 u");
    require(near(object_place_distance_step_scaled(600, 1, scrub::GizmoRate(kCtrl), false), 612),
            "Ctrl tile-drag distance is 0.2x");
    // Rotate / move snap helpers used with Alt.
    require(near(object_snap_angle(37, scrub::kGizmoSnapAngle), 30), "Alt rotate snaps 15 deg");
    std::array<double, 3> point{23, -9, 41};
    require(object_snap_point(point, scrub::kGizmoSnapMove) && point[0] == 16 && point[1] == -16 &&
                point[2] == 48,
            "Alt move snaps 16 u");
    // Gizmo drag travel scales with the same rates: 0.2x / 2.5x of the pointer.
    require(near(object_rotate_from_drag(0, 100 * scrub::GizmoRate(kCtrl)), 10), "Ctrl rotate 0.2x");
    require(near(object_rotate_from_drag(0, 20 * scrub::GizmoRate(kShift)), 25), "Shift rotate 2.5x");
}
} // namespace

int main() {
    try {
        mapping();
        rates();
        snapping();
        slider_scrub();
        field_scrub();
        gizmo_wheel();
    } catch (const std::exception& error) {
        std::cerr << "scrub_math_tests: " << error.what() << "\n";
        return 1;
    }
    std::puts("scrub math tests passed");
    return 0;
}
