#include "dolly_cinema.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #expr);                         \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

using namespace dolly::cinema;

namespace {

bool near(double a, double b, double eps = 1e-9) {
    return std::fabs(a - b) <= eps;
}

// Reference values produced by dolly/cinema.py (tests/test_cinema.py pins the
// same table), so both evaluators agree to well under 1e-6.
struct ShakeCase {
    std::uint32_t preset;
    double intensity, speed;
    std::uint32_t seed;
    double t;
    double expected[6];
};
constexpr ShakeCase kShakeCases[]{
    {1, 1.0, 1.0, 1u, 0.0, {0.1809958694627795, 0.49312943733052655, -0.0028520793103282973, -0.015156549181804436, 0.009598510586563134, 0.09497054364365744}},
    {1, 1.0, 1.0, 1u, 0.5, {0.16890171597811413, 0.038850240582359856, 0.1386996075233186, 0.057864198131883274, 0.1545165915004283, 0.013730712799572742}},
    {2, 0.7, 1.5, 42u, 3.25, {-0.05429386861329673, -0.05227151547777832, 0.13670917082495848, 0.12149936338104965, 0.004753941678480518, 0.01373222164527947}},
    {3, 1.5, 0.75, 7u, 2.125, {-0.05443220020898681, 0.4404260226633616, 2.7404044305768442, 0.5087703583122402, 0.10457391105485662, 0.4152822065354742}},
    {4, 3.0, 4.0, 9999u, 10.0, {1.0852946419245262, -0.4211611544538211, 1.0072771803878762, -0.43453310312634685, 2.834215154282812, -0.6526283919819362}},
    {3, 1.0, 1.0, 1234u, -1.75, {0.0018307638708397356, 0.3140467803315667, -0.12921530560371958, 0.0500656221057135, 0.2422103261192795, -0.11827053113909138}},
    {1, 2.0, 0.25, 5u, 123.456, {0.14768295564869513, 0.11582201953545658, 0.4042357873058381, -0.5723057463066387, 0.20766884144466283, -0.09898671284347849}},
};

void test_hash_matches_python() {
    CHECK(splitmix32(0) == 2462723854u);
    CHECK(splitmix32(1) == 2527132011u);
    CHECK(splitmix32(0xffffffffu) == 920564995u);
    CHECK(channel_salt(5, 2) == 3438840106u);
}

void test_shake_matches_reference() {
    for (const auto& c : kShakeCases) {
        const auto v = evaluate_shake(Shake(c.preset), c.intensity, c.speed, c.seed, c.t);
        for (std::size_t i = 0; i < 6; ++i)
            CHECK(near(v[i], c.expected[i], 1e-12));
    }
    // Off, zero intensity and a bad preset are silent.
    for (const auto& v : {evaluate_shake(Shake::Off, 1, 1, 1, 2.0),
                          evaluate_shake(Shake::Handheld, 0, 1, 1, 2.0),
                          evaluate_shake(Shake::Count, 1, 1, 1, 2.0)})
        for (double x : v)
            CHECK(x == 0.0);
    // Deterministic and bounded: |fbm| <= 1, so each channel stays within its
    // amplitude (walk adds its gait terms).
    for (int i = 0; i < 2000; ++i) {
        const double t = i * 0.0137;
        const auto a = evaluate_shake(Shake::Handheld, 1, 1, 9, t);
        const auto b = evaluate_shake(Shake::Handheld, 1, 1, 9, t);
        for (std::size_t c = 0; c < 6; ++c)
            CHECK(a[c] == b[c]);
        CHECK(std::fabs(a[0]) <= 0.6 + 1e-12 && std::fabs(a[4]) <= 0.55 + 1e-12);
        const auto w = evaluate_shake(Shake::Walk, 1, 1, 9, t);
        CHECK(std::fabs(w[2]) <= 2.2 * 1.55 + 1e-12);
    }
    // Different seeds differ; the noise is continuous across a lattice cell.
    CHECK(evaluate_shake(Shake::Handheld, 1, 1, 1, 0.7)[0] !=
          evaluate_shake(Shake::Handheld, 1, 1, 2, 0.7)[0]);
    const double edge = 1.0 / 1.1;
    CHECK(near(evaluate_shake(Shake::Handheld, 1, 1, 3, edge - 1e-9)[1],
               evaluate_shake(Shake::Handheld, 1, 1, 3, edge + 1e-9)[1], 1e-6));
}

void test_apply_shake_uses_local_basis() {
    double position[3]{100.0, -50.0, 64.0}, angles[3]{12.0, -35.0, 8.0};
    apply_shake(position, angles, evaluate_shake(Shake::Handheld, 1.0, 1.0, 3, 1.3));
    CHECK(near(position[0], 99.43158544041334));
    CHECK(near(position[1], -50.009344978572045));
    CHECK(near(position[2], 63.84850682338282));
    CHECK(near(angles[0], 11.73439807919842));
    CHECK(near(angles[1], -34.87683007578459));
    CHECK(near(angles[2], 8.15735416845982));
    // Pure local forward at yaw 90 moves along +Y.
    double p[3]{0, 0, 0}, a[3]{0, 90, 0};
    apply_shake(p, a, ShakeSample{0, 10, 0, 0, 0, 0});
    CHECK(near(p[0], 0, 1e-9) && near(p[1], 10, 1e-9) && near(p[2], 0, 1e-9));
}

void test_look_at() {
    const double position[3]{100.0, -50.0, 64.0}, target[3]{-300.0, 80.0, 120.0};
    double full[3]{10.0, 170.0, 5.0}, part[3]{10.0, 170.0, 5.0};
    apply_look_at(position, full, target, 1.0);
    apply_look_at(position, part, target, 0.35);
    CHECK(near(full[0], -7.584027916167727) && near(full[1], 161.99583839408663) &&
          full[2] == 5.0);
    CHECK(near(part[0], 3.845590229341296) && near(part[1], 167.1985434379303) &&
          part[2] == 5.0);
    // Positive pitch looks down; a target straight below aims at +90 and keeps yaw.
    double down[3]{0, 42.0, 0};
    const double below[3]{100.0, -50.0, 0.0};
    apply_look_at(position, down, below, 1.0);
    CHECK(near(down[0], 90.0) && near(down[1], 42.0));
    // Shortest way round: from yaw 170 toward -170 turns +20, not -340.
    const double origin[3]{0, 0, 0};
    const double behind[3]{-100.0, -17.632698070846498, 0.0};
    double wrap[3]{0, 170.0, -12.0};
    apply_look_at(origin, wrap, behind, 0.5);
    CHECK(near(wrap[1], 180.0, 1e-6) && wrap[2] == -12.0);
    // A target on the camera keeps the authored pose.
    double same[3]{3, 4, 5};
    apply_look_at(position, same, position, 1.0);
    CHECK(same[0] == 3 && same[1] == 4 && same[2] == 5);
    CHECK(wrap180(190.0) == -170.0 && wrap180(-180.0) == -180.0 && wrap180(180.0) == -180.0);
}

void test_rack_focus() {
    const double camera[3]{100.0, -50.0, 64.0}, target[3]{-300.0, 80.0, 120.0};
    CHECK(near(rack_focus_distance(camera, target, -20.0), 404.30649299769146));
    CHECK(rack_focus_distance(camera, camera, -100.0) == kFocusMin);
    const double far[3]{1e6, 0, 0};
    CHECK(rack_focus_distance(camera, far, 0.0) == kFocusMax);
    RackFocusFilter filter;
    CHECK(filter.sample(100, 0, 0.5) == 100);
    CHECK(near(filter.sample(200, 1.0 / 30, 0.5), 106.44930149683822));
    // Duplicate-phase frames (dt == 0 while primed) preserve smoothed state.
    CHECK(near(filter.sample(200, 0.0, 0.5), 106.44930149683822));
    CHECK(near(filter.sample(200, 1.0 / 30, 0.5), 112.48266809570524));
    CHECK(near(filter.sample(50, 0.25, 0.5), 87.89765390069361));
    // No smoothing or a backward step snaps; reset forgets the history.
    CHECK(filter.sample(10, 1.0 / 30, 0.0) == 10);
    CHECK(filter.sample(20, -1, 0.5) == 20);
    filter.reset();
    CHECK(filter.sample(500, 1, 0.5) == 500);
    // Extreme timestamps do not overflow or produce NaN.
    const auto huge = evaluate_shake(Shake::Handheld, 1.0, 4.0, 1, 1e308);
    for (double v : huge)
        CHECK(v == 0.0);
}

void test_wire_round_trip_and_rejects() {
    Settings s;
    s.look_at_uid = 7;
    s.look_at_anchor = Anchor::Chest;
    s.look_at_weight = 0.5;
    s.look_at_offset = {1.5, -2.0, 4.0};
    s.focus_uid = 9;
    s.focus_anchor = Anchor::Pelvis;
    s.focus_offset = -12.5;
    s.focus_smoothing = 0.75;
    s.shake = Shake::Walk;
    s.shake_intensity = 1.25;
    s.shake_speed = 0.5;
    s.shake_seed = 42;
    CHECK(s.valid());
    const Wire wire = encode(s, 6);
    CHECK(wire.sequence == 6 && wire.abi == kWireAbi && !std::memcmp(wire.magic, "DLYCINE1", 8));
    Settings back;
    CHECK(decode(&wire, sizeof(wire), back));
    CHECK(back.look_at_uid == 7 && back.look_at_anchor == Anchor::Chest &&
          back.look_at_weight == 0.5 && back.look_at_offset[2] == 4.0 && back.focus_uid == 9 &&
          back.focus_anchor == Anchor::Pelvis && back.focus_offset == -12.5 &&
          back.focus_smoothing == 0.75 && back.shake == Shake::Walk &&
          back.shake_intensity == 1.25 && back.shake_speed == 0.5 && back.shake_seed == 42);
    CHECK(!decode(&wire, sizeof(wire) - 1, back));
    auto bad = [&](auto mutate) {
        Wire w = wire;
        mutate(w);
        Settings untouched;
        untouched.shake_seed = 77;
        CHECK(!decode(w, untouched));
        CHECK(untouched.shake_seed == 77);
    };
    bad([](Wire& w) { w.magic[7] = '2'; });
    bad([](Wire& w) { w.abi = 2; });
    bad([](Wire& w) { w.flags = 1; });
    bad([](Wire& w) { w.look_at_anchor = 4; });
    bad([](Wire& w) { w.focus_anchor = 9; });
    bad([](Wire& w) { w.shake_preset = 5; });
    bad([](Wire& w) { w.look_at_weight = 1.5f; });
    bad([](Wire& w) { w.look_at_offset[1] = 1001.0f; });
    bad([](Wire& w) { w.look_at_offset[0] = std::nanf(""); });
    bad([](Wire& w) { w.focus_offset = 501.0f; });
    bad([](Wire& w) { w.focus_smoothing = 2.5f; });
    bad([](Wire& w) { w.shake_intensity = 3.5f; });
    bad([](Wire& w) { w.shake_speed = 0.2f; });
    bad([](Wire& w) { w.shake_seed = 0; });
    bad([](Wire& w) { w.shake_seed = 10000; });
    CHECK(anchor_offset_z(Anchor::Origin) == 0 && anchor_offset_z(Anchor::Pelvis) == 36 &&
          anchor_offset_z(Anchor::Chest) == 52 && anchor_offset_z(Anchor::Head) == 66);
}

void test_framing_flags() {
    // Legacy: 0 hidden, 1 thirds + cross with no matte or safe frames.
    CHECK(valid_framing_flags(0) && valid_framing_flags(1) && !valid_framing_flags(2));
    const auto legacy = decode_framing_flags(1);
    CHECK(legacy.guides == (kGuideThirds | kGuideCross) && legacy.aspect == 0 &&
          legacy.opacity == kOpacityDefault);
    CHECK(!decode_framing_flags(0).active());
    CHECK(encode_framing_flags(legacy) == 1);
    const FramingGuide g{kGuideSafe, 1, 60};
    const auto flags = encode_framing_flags(g);
    CHECK(flags == (kFramingExtended | 0x4u | (1u << 4) | (60u << 8)));
    CHECK(valid_framing_flags(flags));
    const auto back = decode_framing_flags(flags);
    CHECK(back.guides == kGuideSafe && back.aspect == 1 && back.opacity == 60);
    // 4:3 (slot 6) and 1:1 square (slot 7) fill the 3-bit aspect field.
    static_assert(kAspectPresetCount == kAspectMask + 1, "aspect slots fill 3 bits");
    for (std::uint32_t slot : {6u, 7u}) {
        const auto word = encode_framing_flags(FramingGuide{kGuideThirds, slot, 50});
        CHECK(word == (kFramingExtended | kGuideThirds | (slot << 4) | (50u << 8)));
        CHECK(valid_framing_flags(word));
        const auto round = decode_framing_flags(word);
        CHECK(round.aspect == slot && round.guides == kGuideThirds && round.opacity == 50);
    }
    CHECK(near(aspect_ratio(6), 4.0 / 3.0, 1e-12) && near(aspect_ratio(7), 1.0, 1e-12));
    CHECK(aspect_ratio(8) == 0.0);
    CHECK(!valid_framing_flags(kFramingExtended | (8u << 4)));
    CHECK(!valid_framing_flags(kFramingExtended | (101u << 8)));
    CHECK(!valid_framing_flags(kFramingExtended | 0x8u));
    CHECK(encode_framing_flags(FramingGuide{0, 0, 40}) == 0);
    const auto matte_only = encode_framing_flags(FramingGuide{0, 4, 100});
    CHECK(decode_framing_flags(matte_only).active());
    // 2.39 letterboxes 16:9, 9:16 pillarboxes it.
    const auto scope = matte_rect(1920, 1080, 1);
    CHECK(scope.x0 == 0 && scope.x1 == 1920 && near(scope.y1 - scope.y0, 1920 / 2.39, 1e-3) &&
          near(scope.y0, (1080 - 1920 / 2.39) / 2, 1e-3));
    const auto tall = matte_rect(1920, 1080, 5);
    CHECK(tall.y0 == 0 && tall.y1 == 1080 && near(tall.x1 - tall.x0, 1080 * 9.0 / 16, 1e-3));
    // 4:3 and 1:1 pillarbox a 16:9 viewport and letterbox a narrower one.
    const auto academy = matte_rect(1920, 1080, 6);
    CHECK(academy.y0 == 0 && academy.y1 == 1080 && near(academy.x1 - academy.x0, 1440, 1e-3) &&
          near(academy.x0, 240, 1e-3));
    const auto square = matte_rect(1920, 1080, 7);
    CHECK(square.y0 == 0 && square.y1 == 1080 && near(square.x1 - square.x0, 1080, 1e-3) &&
          near(square.x0, 420, 1e-3));
    const auto portrait_academy = matte_rect(1080, 1920, 6);
    CHECK(portrait_academy.x0 == 0 && portrait_academy.x1 == 1080 &&
          near(portrait_academy.y1 - portrait_academy.y0, 810, 1e-3) &&
          near(portrait_academy.y0, 555, 1e-3));
    const auto portrait_square = matte_rect(1080, 1920, 7);
    CHECK(portrait_square.x0 == 0 && portrait_square.x1 == 1080 &&
          near(portrait_square.y1 - portrait_square.y0, 1080, 1e-3) &&
          near(portrait_square.y0, 420, 1e-3));
    const auto exact = matte_rect(1440, 1080, 6);
    CHECK(exact.x0 == 0 && exact.y0 == 0 && near(exact.x1, 1440, 1e-3) && near(exact.y1, 1080, 1e-3));
    const auto out_of_range = matte_rect(1920, 1080, 8);
    CHECK(out_of_range.x0 == 0 && out_of_range.x1 == 1920 && out_of_range.y1 == 1080);
    const auto full = matte_rect(1920, 1080, 0);
    CHECK(full.x0 == 0 && full.y0 == 0 && full.x1 == 1920 && full.y1 == 1080);
}

void test_keyframeable_shake_round_trip() {
    Settings s;
    s.shake = Shake::Impact;
    s.shake_intensity = 0.0;
    s.shake_speed = 1.0;
    s.shake_seed = 42;
    s.shake_key_count = 3;
    s.shake_keys[0] = {1.0, 0.0, 1.0};
    s.shake_keys[1] = {2.0, 2.0, 2.0};
    s.shake_keys[2] = {3.0, 0.0, 1.0};
    CHECK(s.valid() && s.shake_enabled());
    double inten = -1.0, spd = -1.0;
    sample_shake_params(s, 0.25, inten, spd);
    CHECK(near(inten, 0.0) && near(spd, 1.0));
    sample_shake_params(s, 1.5, inten, spd);
    CHECK(near(inten, 1.0) && near(spd, 1.5));
    sample_shake_params(s, 2.0, inten, spd);
    CHECK(near(inten, 2.0) && near(spd, 2.0));
    sample_shake_params(s, 5.0, inten, spd);
    CHECK(near(inten, 0.0) && near(spd, 1.0));
    const auto at_peak = evaluate_shake_at(s, 2.0);
    const auto direct = evaluate_shake(Shake::Impact, 2.0, 2.0, 42, 2.0);
    for (int i = 0; i < 6; ++i)
        CHECK(near(at_peak[std::size_t(i)], direct[std::size_t(i)]));
    // Standalone fixed-size DLYSHK1 round-trip.
    const ShakeKeysWire kw = encode_shake_keys(s, 12);
    CHECK(kw.sequence == 12 && kw.abi == kShakeKeysAbi && kw.count == 3);
    Settings decoded;
    CHECK(decode_shake_keys(kw, decoded));
    CHECK(decoded.shake_key_count == 3 && near(decoded.shake_keys[1].intensity, 2.0, 1e-5) &&
          near(decoded.shake_keys[1].speed, 2.0, 1e-5));
    // Combined DLYCINE1 + compact DLYSHK1 shot-block decode.
    const Wire base = encode(s, 0);
    std::uint8_t combined[sizeof(Wire) + 16 + 3 * sizeof(ShakeKeyWire)]{};
    std::memcpy(combined, &base, sizeof(Wire));
    std::memcpy(combined + sizeof(Wire), &kw, 16 + 3 * sizeof(ShakeKeyWire));
    Settings shot_back;
    CHECK(decode(combined, sizeof(combined), shot_back));
    CHECK(shot_back.shake == Shake::Impact && shot_back.shake_key_count == 3 &&
          near(shot_back.shake_keys[1].time, 2.0, 1e-5) &&
          near(shot_back.shake_keys[1].intensity, 2.0, 1e-5));
    // Social 9:16 safe-zone presets (B-07) round-trip in bits 16..17.
    for (std::uint32_t preset = 0; preset < kSocialPresetCount; ++preset) {
        const FramingGuide g{kGuideThirds, 5, 80, preset};
        const std::uint32_t f = encode_framing_flags(g);
        CHECK(valid_framing_flags(f));
        const FramingGuide back = decode_framing_flags(f);
        CHECK(back.guides == g.guides && back.aspect == g.aspect && back.opacity == g.opacity &&
              back.social_safe == preset);
    }
}

void test_physical_shake_parity_and_wire() {
    // Golden reference table matching tests/test_physical_shake.py to < 1e-12.
    {
        const auto cfg = physical_recipe(Shake::Handheld);
        const auto v90 = evaluate_physical_shake(cfg, 1.25, 90.0, 0.0, nullptr);
        const double exp90[6]{0.21149081756165186, 0.1309874487068954, -0.07905139713339696,
                              0.11204023128129066, 0.10061020403009419, 0.030310677158188314};
        for (int i = 0; i < 6; ++i)
            CHECK(near(v90[std::size_t(i)], exp90[i], 1e-12));

        const auto v45 = evaluate_physical_shake(cfg, 1.25, 45.0, 0.0, nullptr);
        const double exp45[6]{0.21149081756165186, 0.1309874487068954, -0.07905139713339696,
                              0.04640858332812889, 0.04167411102238924, 0.012555093563633983};
        for (int i = 0; i < 6; ++i)
            CHECK(near(v45[std::size_t(i)], exp45[i], 1e-12));

        auto no_fov = cfg;
        no_fov.match_fov = false;
        const auto vnf = evaluate_physical_shake(no_fov, 1.25, 45.0, 0.0, nullptr);
        for (int i = 0; i < 6; ++i)
            CHECK(near(vnf[std::size_t(i)], exp90[i], 1e-12));
    }
    {
        auto cfg = physical_recipe(Shake::Breath);
        cfg.seed = 42;
        const auto v = evaluate_physical_shake(cfg, 3.75, 75.0, 0.0, nullptr);
        const double exp[6]{-0.03442643501509654, -0.07705011313065838, -0.4825125650671528,
                            0.15006322405688377, 0.048667626420509855, 0.0013695223175109864};
        for (int i = 0; i < 6; ++i)
            CHECK(near(v[std::size_t(i)], exp[i], 1e-12));
    }
    {
        auto cfg = physical_recipe(Shake::Walk);
        cfg.seed = 7;
        const double acc[3]{120.0, -85.0, 40.0};
        const auto v = evaluate_physical_shake(cfg, 2.125, 90.0, 310.0, acc);
        const double exp[6]{0.9604657081507725, 0.9077713465991767, -2.033515922882205,
                            0.5909576213273803, 0.03510052757407855, 0.6929484671606826};
        for (int i = 0; i < 6; ++i)
            CHECK(near(v[std::size_t(i)], exp[i], 1e-12));
    }
    {
        auto cfg = physical_recipe(Shake::Impact);
        cfg.seed = 99;
        const double acc[3]{-300.0, 260.0, -180.0};
        const auto v = evaluate_physical_shake(cfg, 4.5, 110.0, 420.0, acc);
        const double exp[6]{1.3166223760932905, -0.3559487527463495, 0.7452563841942642,
                            -0.5387298169802412, 0.18273662107681443, -1.9664175560911688};
        for (int i = 0; i < 6; ++i)
            CHECK(near(v[std::size_t(i)], exp[i], 1e-12));
    }
    {
        dolly::phys_shake_wire::Config kcfg{};
        kcfg.enabled = true;
        kcfg.match_fov = true;
        kcfg.physical_mode = true;
        kcfg.amount = 0.0;
        kcfg.momentum = 0.0;
        kcfg.steps = 0.0;
        kcfg.weight_kg = 2.5;
        kcfg.seed = 1;
        kcfg.knock_count = 3;
        kcfg.knocks[0] = {1.0, 1.5, 0.6, dolly::phys_shake_wire::KnockKind::Rattle, 11u};
        kcfg.knocks[1] = {1.0, 1.2, 0.8, dolly::phys_shake_wire::KnockKind::Push, 22u};
        kcfg.knocks[2] = {1.0, 2.0, 0.4, dolly::phys_shake_wire::KnockKind::Jolt, 33u};
        const auto v = evaluate_physical_shake(kcfg, 1.12, 90.0, 0.0, nullptr);
        const double exp[6]{0.3487459058924056, -2.5407125860042115, 2.9303447352485277,
                            1.7798632677611166, -0.3835988611978029, -1.943717469181854};
        for (int i = 0; i < 6; ++i)
            CHECK(near(v[std::size_t(i)], exp[i], 1e-12));

        // Wire encode/decode round-trip.
        const auto w = dolly::phys_shake_wire::encode(kcfg, 10);
        dolly::phys_shake_wire::Config back{};
        CHECK(dolly::phys_shake_wire::decode(w, back));
        CHECK(back.sequence == 10 && back.knock_count == 3 &&
              back.knocks[2].kind == dolly::phys_shake_wire::KnockKind::Jolt);
    }
    {
        PhysicalSpringFilter sf;
        double out[3]{};
        const double a0[3]{100.0, -50.0, 25.0};
        const double a1[3]{300.0, 150.0, -100.0};
        const double a2[3]{0.0, 0.0, 0.0};
        sf.step(a0, 0.0, 3.0, out);
        CHECK(near(out[0], 100.0) && near(out[1], -50.0) && near(out[2], 25.0));
        sf.step(a1, 1.0 / 60.0, 3.0, out);
        CHECK(near(out[0], 110.93671632761864, 1e-11) &&
              near(out[1], -39.06328367238136, 1e-11) &&
              near(out[2], 18.16455229523835, 1e-11));
        sf.step(a1, 1.0 / 60.0, 3.0, out);
        CHECK(near(out[0], 133.35419462757753, 1e-11) &&
              near(out[1], -16.64580537242247, 1e-11) &&
              near(out[2], 4.153628357764047, 1e-11));
        sf.step(a2, 0.05, 3.0, out);
        CHECK(near(out[0], 125.04215287534993, 1e-11) &&
              near(out[1], 20.821410405294806, 1e-11) &&
              near(out[2], -17.35591243956155, 1e-11));
    }
}

} // namespace

int main() {
    test_hash_matches_python();
    test_shake_matches_reference();
    test_apply_shake_uses_local_basis();
    test_look_at();
    test_rack_focus();
    test_wire_round_trip_and_rejects();
    test_framing_flags();
    test_keyframeable_shake_round_trip();
    test_physical_shake_parity_and_wire();
    std::puts("cinema tests passed");
    return 0;
}
