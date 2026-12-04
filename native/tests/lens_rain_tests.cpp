// Lens rain simulation checks: determinism, resets, pause, cover and bounds.
#include "dolly_lens_rain.hpp"
#include "dolly_lens_rain_wire.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

// A camera that pans and moves forward at a constant rate, in steady rain.
lens_rain::Inputs scene_at(double t) {
    lens_rain::Inputs in;
    in.replay_time = t;
    in.rain = 0.8f;
    in.wind = {0.3f, 0.2f, 0.0f};
    const float yaw = static_cast<float>(0.25 * t); // radians
    in.forward = {std::cos(yaw), std::sin(yaw), 0.0f};
    in.right = {std::sin(yaw), -std::cos(yaw), 0.0f};
    in.up = {0.0f, 0.0f, 1.0f};
    in.position = {static_cast<float>(120.0 * t), 0.0f, 64.0f};
    return in;
}

struct Scene : lens_rain::InputSource {
    lens_rain::Inputs at(double t) const override { return scene_at(t); }
};

// The same camera without the pan: straight-line motion only.
lens_rain::Inputs straight_at(double t) {
    lens_rain::Inputs in = scene_at(t);
    in.forward = {1.0f, 0.0f, 0.0f};
    in.right = {0.0f, -1.0f, 0.0f};
    return in;
}

lens_rain::Settings shot() {
    lens_rain::Settings s;
    s.amount = 0.6f;
    s.seed = 0xC0FFEEu;
    return s;
}

enum class Mode { exact, interpolated, straight };

// Plays [start, end] at `fps`, starting with a seek to `start`.
lens_rain::Simulator play(double start, double end, int fps, Mode mode = Mode::exact) {
    lens_rain::Simulator sim;
    const lens_rain::Settings s = shot();
    const Scene scene;
    const lens_rain::InputSource* exact = mode == Mode::exact ? &scene : nullptr;
    auto sample = [mode](double t) {
        return mode == Mode::straight ? straight_at(t) : scene_at(t);
    };
    lens_rain::Inputs first = sample(start);
    first.seeking = true;
    sim.advance(s, first, exact);
    const long long frames = std::llround((end - start) * fps);
    for (long long i = 1; i <= frames; ++i)
        sim.advance(s, sample(start + static_cast<double>(i) / fps), exact);
    return sim;
}

void frame_rate_independence() {
    const auto a = play(10.0, 14.0, 30);
    const auto b = play(10.0, 14.0, 120);
    const auto c = play(10.0, 14.0, 60);
    expect(a.step_index() == b.step_index(), "30/120 fps reach the same step");
    expect(a.state_hash() == b.state_hash(), "30 and 120 fps give the same lens");
    expect(a.state_hash() == c.state_hash(), "30 and 60 fps give the same lens");
    expect(!a.drops().empty(), "steady rain leaves drops on the lens");

    // Without an exact source, straight-line motion still matches exactly.
    const auto d = play(10.0, 14.0, 30, Mode::straight);
    const auto e = play(10.0, 14.0, 120, Mode::straight);
    expect(d.state_hash() == e.state_hash(),
           "interpolated straight motion matches at 30 and 120 fps");

    // A turning camera without an exact source is only approximately equal.
    const auto f = play(10.0, 14.0, 30, Mode::interpolated);
    const auto g = play(10.0, 14.0, 120, Mode::interpolated);
    const double fc = static_cast<double>(f.drops().size()),
                 gc = static_cast<double>(g.drops().size());
    expect(std::fabs(fc - gc) <= 0.25 * std::max(fc, gc) + 2.0, "interpolated preview stays close");
    std::printf("fps: %zu drops, %zu beads, hash %016llx\n", a.drops().size(), a.beads().size(),
                static_cast<unsigned long long>(a.state_hash()));
}

// A camera dollying straight ahead at `speed` units per second (optionally
// strafing and turning), with a Motion reaction of `reaction`.
struct Dolly : lens_rain::InputSource {
    float speed = 900.0f;
    float strafe = 0.0f;
    float turn = 0.0f; // radians per second, to the left
    float reaction = 0.75f;
    lens_rain::Inputs at(double t) const override {
        lens_rain::Inputs in;
        in.replay_time = t;
        in.rain = 0.8f;
        const float yaw = static_cast<float>(turn * t);
        in.forward = {std::cos(yaw), std::sin(yaw), 0.0f};
        in.right = {std::sin(yaw), -std::cos(yaw), 0.0f};
        in.up = {0.0f, 0.0f, 1.0f};
        in.position = {static_cast<float>(speed * t), static_cast<float>(-strafe * t), 64.0f};
        in.motion_reaction = reaction;
        return in;
    }
};

lens_rain::Simulator play_source(const lens_rain::InputSource& source, double start, double end,
                                 int fps, bool exact = true) {
    lens_rain::Simulator sim;
    const lens_rain::Settings s = shot();
    lens_rain::Inputs first = source.at(start);
    first.seeking = true;
    sim.advance(s, first, exact ? &source : nullptr);
    const long long frames = std::llround((end - start) * fps);
    for (long long i = 1; i <= frames; ++i)
        sim.advance(s, source.at(start + static_cast<double>(i) / fps), exact ? &source : nullptr);
    return sim;
}

void motion_reaction_off_is_bit_identical() {
    // Pinned before Motion reaction existed: the legacy 30 fps scene's lens.
    constexpr unsigned long long kLegacyHash = 0x1ba95403de07fb59ull;
    const auto legacy = play(10.0, 14.0, 30);
    expect(legacy.state_hash() == kLegacyHash, "motion reaction 0 keeps the legacy state hash");
    // At 0, velocity and turn rates (measured or not) never reach the lens.
    struct Moving : lens_rain::InputSource {
        lens_rain::Inputs at(double t) const override {
            lens_rain::Inputs in = scene_at(t);
            in.velocity = {900.0f, -300.0f, 40.0f};
            in.angular_velocity = {20.0f, -90.0f, 5.0f};
            in.motion_known = true;
            return in;
        }
    } moving;
    const auto ignored = play_source(moving, 10.0, 14.0, 30);
    expect(ignored.state_hash() == kLegacyHash, "motion fields are ignored at reaction 0");
    const lens_rain::Simulator live = play(10.0, 14.0, 30, Mode::interpolated);
    struct Live : lens_rain::InputSource {
        lens_rain::Inputs at(double t) const override { return scene_at(t); }
    } plain;
    expect(play_source(plain, 10.0, 14.0, 30, false).state_hash() == live.state_hash(),
           "the live path is unchanged at reaction 0");
}

void motion_reaction_is_frame_rate_independent() {
    Dolly dolly;
    dolly.strafe = 250.0f;
    dolly.turn = 0.6f;
    const auto a = play_source(dolly, 10.0, 14.0, 30);
    const auto b = play_source(dolly, 10.0, 14.0, 60);
    const auto c = play_source(dolly, 10.0, 14.0, 120);
    expect(a.state_hash() == b.state_hash(), "motion reaction: 30 and 60 fps match");
    expect(a.state_hash() == c.state_hash(), "motion reaction: 30 and 120 fps match");
    // A re-render reproduces the lens exactly.
    expect(play_source(dolly, 10.0, 14.0, 60).state_hash() == b.state_hash(),
           "motion reaction re-renders identically");
    std::printf("motion: %zu drops, %zu beads, hash %016llx\n", a.drops().size(),
                a.beads().size(), static_cast<unsigned long long>(a.state_hash()));
}

void forward_motion_raises_activity() {
    Dolly still;
    still.speed = 0.0f;
    Dolly forward;
    const auto rest = play_source(still, 10.0, 14.0, 60);
    const auto rush = play_source(forward, 10.0, 14.0, 60);
    expect(rush.next_id() > rest.next_id() + 40, "dollying forward meets more drops");
    expect(rush.state_hash() != rest.state_hash(), "forward motion changes the lens");
    // A still camera with a Motion reaction set matches the legacy lens exactly.
    Dolly off = still;
    off.reaction = 0.0f;
    expect(play_source(off, 10.0, 14.0, 60).state_hash() == rest.state_hash(),
           "a still camera reacts to nothing");
    // A fast strafe streaks water: more trail beads than at rest.
    Dolly strafe = still;
    strafe.strafe = 1200.0f;
    const auto swept = play_source(strafe, 10.0, 14.0, 60);
    expect(swept.beads().size() > rest.beads().size(), "a fast strafe streaks the drops");
    std::printf("motion: rest %u drops seen, forward %u, strafe beads %zu vs %zu\n",
                rest.next_id(), rush.next_id(), swept.beads().size(), rest.beads().size());
}

void derive_motion_is_bounded() {
    lens_rain::Inputs a, b;
    b.position = {12.0f, 0.0f, 0.0f};
    lens_rain::Vec3 v, w;
    lens_rain::derive_motion(a, b, 0.01, v, w);
    expect(std::fabs(v.x - 1200.0f) < 0.5f && v.y == 0.0f, "velocity from a pose delta");
    // Turning left (forward swings toward +Y, the camera's -right) is a positive yaw.
    const float turn = 0.02f;
    b = a;
    b.forward = {std::cos(turn), std::sin(turn), 0.0f};
    b.right = {std::sin(turn), -std::cos(turn), 0.0f};
    lens_rain::derive_motion(a, b, 0.01, v, w);
    expect(std::fabs(w.y - turn * 57.2957795f / 0.01f) < 1.0f && std::fabs(w.x) < 1e-3f,
           "a left turn is a positive yaw rate");
    // A cut or a stale delta is no motion.
    b = a;
    b.position = {9000.0f, 0.0f, 0.0f};
    lens_rain::derive_motion(a, b, 0.01, v, w);
    expect(v.x == 0.0f && w.y == 0.0f, "a teleport reads as no motion");
    lens_rain::derive_motion(a, a, 1.0, v, w);
    expect(v.x == 0.0f, "a stale pose delta reads as no motion");
}

void warm_up_opens_wet() {
    lens_rain::Simulator sim;
    lens_rain::Inputs in = scene_at(5.0);
    in.seeking = true;
    sim.advance(shot(), in);
    expect(sim.drops().size() >= 10, "a shot opening in rain starts wet");
}

void seek_reproduces_state() {
    // Play forward to 6 s, then seek back to 2 s: must equal a fresh seek to 2 s.
    auto sim = play(0.0, 6.0, 60);
    lens_rain::Inputs back = scene_at(2.0);
    back.seeking = true;
    sim.advance(shot(), back);
    lens_rain::Simulator fresh;
    fresh.advance(shot(), back);
    expect(sim.state_hash() == fresh.state_hash(), "seek reproduces the fresh state");

    // Backward time without a seek flag also resets to the same state.
    auto rewound = play(0.0, 6.0, 60);
    lens_rain::Inputs earlier = scene_at(2.0);
    const auto before = rewound.resets();
    rewound.advance(shot(), earlier);
    expect(rewound.resets() == before + 1, "backward time resets");
    expect(rewound.state_hash() == fresh.state_hash(), "backward time matches a seek");

    // A jump beyond the limit resets too.
    auto jumped = play(0.0, 1.0, 60);
    const auto jumps = jumped.resets();
    jumped.advance(shot(), scene_at(1.0 + lens_rain::kMaxJumpSeconds + 0.5));
    expect(jumped.resets() == jumps + 1, "a large jump resets");

    // A new seed resets.
    auto reseeded = play(0.0, 1.0, 60);
    const auto seeds = reseeded.resets();
    lens_rain::Settings other = shot();
    other.seed ^= 1u;
    reseeded.advance(other, scene_at(1.0 + 1.0 / 60.0));
    expect(reseeded.resets() == seeds + 1, "a new shot seed resets");
}

void pause_is_a_no_op() {
    auto sim = play(3.0, 5.0, 60);
    const auto hash = sim.state_hash();
    const auto steps = sim.steps_run();
    for (int i = 0; i < 20; ++i)
        sim.advance(shot(), scene_at(5.0));
    expect(sim.state_hash() == hash, "pausing keeps the lens unchanged");
    expect(sim.steps_run() == steps, "pausing runs no steps");
    // Camera moving while paused (frozen replay clock) changes nothing either.
    lens_rain::Inputs moved = scene_at(5.0);
    moved.position.x += 500.0f;
    sim.advance(shot(), moved);
    expect(sim.state_hash() == hash, "camera moves on a frozen clock leave the lens alone");
}

void cover_stops_new_drops() {
    auto sim = play(0.0, 3.0, 60);
    expect(!sim.drops().empty(), "drops exist before going under cover");
    // The first frame under cover blends cover in from 0, so a few drops may
    // still land during it. Count from the first fully covered frame.
    lens_rain::Inputs entering = scene_at(3.0 + 1.0 / 60.0);
    entering.cover = 1.0f;
    sim.advance(shot(), entering);
    const std::uint32_t last_id = sim.next_id();
    for (int i = 2; i <= 120; ++i) { // two seconds under cover
        lens_rain::Inputs in = scene_at(3.0 + i / 60.0);
        in.cover = 1.0f;
        sim.advance(shot(), in);
    }
    expect(sim.next_id() == last_id, "no new drops land under cover");
    expect(!sim.drops().empty(), "drops already on the lens persist under cover");
}

void rain_stop_drains() {
    auto sim = play(0.0, 2.0, 60);
    for (int i = 1; i <= 60 * 30; ++i) {
        lens_rain::Inputs in = scene_at(2.0 + i / 60.0);
        in.rain = 0.0f;
        sim.advance(shot(), in);
    }
    expect(sim.drops().empty(), "the lens drains after the rain stops");
}

void drops_stay_in_picture() {
    lens_rain::Settings s = shot();
    s.amount = 1.0f;
    s.size = 3.0f;
    lens_rain::Simulator sim;
    lens_rain::Inputs in = scene_at(0.0);
    in.aspect = 2.39f; // a letterboxed picture
    in.seeking = true;
    sim.advance(s, in);
    bool inside = true;
    for (int i = 1; i <= 600; ++i) {
        lens_rain::Inputs next = scene_at(i / 60.0);
        next.aspect = 2.39f;
        sim.advance(s, next);
        for (const auto& d : sim.drops())
            inside =
                inside && d.u >= -0.05f && d.u <= 2.39f + 0.05f && d.v >= -0.05f && d.v <= 1.05f;
        inside = inside && sim.drops().size() <= lens_rain::kMaxDrops &&
                 sim.beads().size() <= lens_rain::kMaxBeads;
    }
    expect(inside, "drops stay inside the picture and within capacity");
}

void bad_inputs_are_safe() {
    lens_rain::Simulator sim;
    lens_rain::Inputs in = scene_at(1.0);
    in.rain = NAN;
    in.wind = {INFINITY, 0.0f, 0.0f};
    in.forward = {0.0f, 0.0f, 0.0f};
    in.seeking = true;
    sim.advance(shot(), in);
    lens_rain::Inputs nan_time = scene_at(1.0);
    nan_time.replay_time = NAN;
    sim.advance(shot(), nan_time);
    expect(sim.initialized(), "non-finite inputs do not break the simulation");
}

void editor_block() {
    lens_rain::Wire wire{};
    expect(!lens_rain::decode(wire).has_value(), "an unpublished (zeroed) block is refused");
    std::memcpy(wire.magic, lens_rain::kWireMagic, sizeof(wire.magic));
    wire.abi = lens_rain::kWireAbi;
    wire.flags = lens_rain::kWireFlagEnabled;
    wire.start_tick = 4242;
    wire.amount = 0.5f;
    wire.size = 1.5f;
    wire.slide = 1.0f;
    wire.trails = 0.2f;
    wire.refraction = 0.75f;
    wire.softness = 0.5f;
    const auto good = lens_rain::decode(wire);
    expect(good && good->enabled && good->look.size == 1.5f, "a valid block decodes");
    lens_rain::Wire other = wire;
    other.start_tick = 4243;
    const auto next = lens_rain::decode(other);
    expect(good && next && good->look.seed != next->look.seed,
           "each shot start gets its own drops");

    lens_rain::Wire bad = wire;
    bad.size = 9.0f;
    expect(!lens_rain::decode(bad), "an out-of-range size is refused");
    bad = wire;
    bad.flags = 2;
    expect(!lens_rain::decode(bad), "unknown flags are refused");
    bad = wire;
    bad.softness = NAN;
    expect(!lens_rain::decode(bad), "a non-finite value is refused");
    bad = wire;
    bad.abi = 2;
    expect(!lens_rain::decode(bad), "another ABI is refused");

    // ABI 2: the ABI 1 block plus the Motion reaction and Wet ground extras.
    lens_rain::WireExtras extras{};
    expect(!lens_rain::decode(extras).has_value(), "an unpublished extras block is refused");
    std::memcpy(&extras, &wire, sizeof(wire));
    const auto legacy = lens_rain::decode(extras);
    expect(legacy && legacy->look.size == 1.5f && legacy->motion_reaction == 0.0f &&
               legacy->wet_ground == 0.0f,
           "an ABI 1 block read through the extras layout has no extras");
    extras.motion_reaction = 99.0f; // ignored past an ABI 1 block
    expect(lens_rain::decode(extras).has_value(), "ABI 1 never reads the extras");
    extras.abi = lens_rain::kWireAbiExtras;
    extras.motion_reaction = 0.6f;
    extras.wet_ground = 0.25f;
    const auto surf = lens_rain::decode(extras);
    expect(surf && surf->look.size == 1.5f && surf->motion_reaction == 0.6f &&
               surf->wet_ground == 0.25f && surf->look.seed == good->look.seed,
           "an ABI 2 block decodes its extras");
    lens_rain::WireExtras worse = extras;
    worse.wet_ground = 1.5f;
    expect(!lens_rain::decode(worse), "an out-of-range wet ground is refused");
    worse = extras;
    worse.motion_reaction = NAN;
    expect(!lens_rain::decode(worse), "a non-finite motion reaction is refused");
    worse = extras;
    worse.size = 9.0f;
    expect(!lens_rain::decode(worse), "ABI 2 still checks the ABI 1 fields");
    worse = extras;
    worse.abi = 3;
    expect(!lens_rain::decode(worse), "an unknown ABI is refused");
    expect(lens_rain::valid_extra_value(0.0) && lens_rain::valid_extra_value(1.0) &&
               !lens_rain::valid_extra_value(-0.01) && !lens_rain::valid_extra_value(NAN),
           "editor extras take 0..1");

    expect(lens_rain::valid_panel_value(0, 1.0) && !lens_rain::valid_panel_value(0, 0.5),
           "the switch takes 0 or 1");
    expect(lens_rain::valid_panel_value(2, 3.0) && !lens_rain::valid_panel_value(2, 0.1),
           "drop size follows its range");
    expect(!lens_rain::valid_panel_value(7, 0.0), "no control past softness");
}

} // namespace

int main() {
    frame_rate_independence();
    warm_up_opens_wet();
    seek_reproduces_state();
    pause_is_a_no_op();
    cover_stops_new_drops();
    rain_stop_drains();
    drops_stay_in_picture();
    bad_inputs_are_safe();
    editor_block();
    motion_reaction_off_is_bit_identical();
    motion_reaction_is_frame_rate_independent();
    forward_motion_raises_activity();
    derive_motion_is_bounded();
    if (failures) {
        std::printf("%d lens rain check(s) failed\n", failures);
        return 1;
    }
    std::printf("lens rain checks passed\n");
    return 0;
}
