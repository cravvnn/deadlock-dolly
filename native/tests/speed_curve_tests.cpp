// Speed multiplier curve: the closed-form map shared with dolly.speed_curve
// (golden vectors hard-coded on both sides), DLYSPD01 load checks, the
// scene_anim_speed (242) payload rules, the DLYTME01 decode and the Stage
// clock through a curve.
#include "dolly_shot_timing.hpp"
#include "dolly_speed_curve.hpp"
#include "dolly_stage.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace sc = dolly::speed_curve;

namespace {
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

bool near(double a, double b, double tolerance = 1e-9) { return std::fabs(a - b) <= tolerance; }

const sc::Key kCurveA[]{{0, 1, sc::kEaseSmooth},
                        {3, 0.1, sc::kEaseSmooth},
                        {6, 2.5, sc::kEaseLinear},
                        {9, 1, sc::kEaseSmooth}};
const sc::Key kCurveB[]{{2, 0.25, sc::kEaseStep}, {4, 2, sc::kEaseLinear}, {7, 0.5, sc::kEaseSmooth}};

void test_golden_vectors() {
    struct Row {
        const sc::Key* keys;
        std::size_t count;
        double shot, gain;
        std::size_t pieces;
        double out, out_at, out_t, shot_at, shot_tau;
        std::uint64_t frames;
    };
    const Row rows[]{
        {kCurveA, 4, 10, 1.0, 34, 17.818311486793093, 14.542925769585308, 5.0, 2.868714955536103,
         8.0, 1070},
        {kCurveA, 4, 10, 0.5, 34, 35.636622973586185, 29.085851539170616, 5.0, 2.27262420219659,
         8.0, 2139},
        {kCurveA, 4, 10, 4.0, 35, 4.939311449017222, 3.6893114490172216, 5.0, 22.242754203931113,
         8.0, 297},
        {kCurveB, 3, 8, 1.0, 4, 20.77258872223978, 12.0, 3.0, 2.5, 10.0, 1247},
    };
    for (const Row& row : rows) {
        sc::Map map;
        require(map.compile(row.keys, row.count, row.shot, row.gain), "golden curve compiles");
        require(map.pieces().size() == row.pieces, "golden piece count");
        require(near(map.out_duration(), row.out), "golden output duration");
        require(near(map.out_time(row.out_t), row.out_at), "golden out_time");
        require(near(map.shot_time(row.shot_tau), row.shot_at), "golden shot_time");
        require(map.frames(60) == row.frames, "golden frame count at 60 fps");
        require(near(map.shot_duration(), row.shot), "golden shot duration");
    }
}

void test_round_trip_and_advance() {
    std::uint32_t seed = 12345;
    auto next = [&] {
        seed = seed * 1664525u + 1013904223u;
        return double(seed >> 8) / double(1u << 24);
    };
    for (int curve = 0; curve < 200; ++curve) {
        std::vector<sc::Key> keys;
        const int count = 1 + int(next() * 12);
        double time = next() * 2;
        for (int i = 0; i < count; ++i) {
            keys.push_back({time, 0.05 + next() * 3.95, std::uint32_t(next() * 3) % 3});
            time += 0.05 + next() * 2;
        }
        const double gain = 0.05 + next() * 3.95;
        sc::Map map;
        require(map.compile(keys.data(), keys.size(), 10.0, gain), "random curve compiles");
        for (int i = 0; i <= 50; ++i) {
            const double t = 10.0 * i / 50;
            require(std::fabs(map.shot_time(map.out_time(t)) - t) <= 1e-9, "round trip");
            const double e = map.speed_at(t);
            require(e >= sc::kSpeedMin - 1e-12 && e <= sc::kSpeedMax + 1e-12, "speed clamped");
        }
        require(map.min_speed() <= map.max_speed(), "min <= max speed");
    }
    // Frame-by-frame stepping matches the closed form.
    sc::Map map;
    map.compile(kCurveA, 4, 10, 1.0);
    double phase = 0;
    for (int frame = 1; frame <= 1070; ++frame) {
        phase = map.advance(phase, 1.0 / 60.0);
        require(std::fabs(phase - map.shot_time(frame / 60.0)) <= 1e-9, "advance stepping");
    }
    // No keys: a constant 1x piece; the map's speeds stay in range.
    sc::Map flat;
    require(flat.compile(nullptr, 0, 5.0) && flat.pieces().size() == 1 &&
                near(flat.out_duration(), 5.0) && near(flat.speed_at(2.0), 1.0),
            "empty curve is a constant piece");
    require(!flat.compile(kCurveA, 4, 0.0) && flat.empty(), "zero duration refused");
}

std::vector<unsigned char> block_of(const sc::Map& map) {
    std::vector<unsigned char> bytes(sc::kHeaderBytes + sc::kPieceBytes * map.pieces().size());
    std::memcpy(bytes.data(), sc::kBlockMagic, 8);
    const std::uint32_t abi = sc::kBlockAbi, count = std::uint32_t(map.pieces().size());
    const double shot = map.shot_duration(), out = map.out_duration();
    std::memcpy(bytes.data() + 8, &abi, 4);
    std::memcpy(bytes.data() + 12, &count, 4);
    std::memcpy(bytes.data() + 16, &shot, 8);
    std::memcpy(bytes.data() + 24, &out, 8);
    for (std::size_t i = 0; i < map.pieces().size(); ++i)
        std::memcpy(bytes.data() + sc::kHeaderBytes + sc::kPieceBytes * i, &map.pieces()[i],
                    sizeof(sc::Piece));
    return bytes;
}

void test_load() {
    static_assert(sizeof(sc::Piece) == sc::kPieceBytes, "DLYSPD01 piece is <5d>");
    sc::Map compiled;
    compiled.compile(kCurveA, 4, 10, 1.0);
    const auto good = block_of(compiled);
    sc::Map loaded;
    require(loaded.load(good.data(), good.size()), "compiled block loads");
    require(near(loaded.out_duration(), compiled.out_duration()) &&
                loaded.pieces().size() == compiled.pieces().size() &&
                near(loaded.shot_time(8.0), compiled.shot_time(8.0)),
            "loaded block matches");
    auto refused = [&](auto edit, const char* message) {
        auto bytes = good;
        edit(bytes);
        sc::Map map;
        require(!map.load(bytes.data(), bytes.size()) && map.empty(), message);
    };
    auto put = [](std::vector<unsigned char>& bytes, std::size_t at, double value) {
        std::memcpy(bytes.data() + at, &value, 8);
    };
    const std::size_t first = sc::kHeaderBytes;
    refused([](auto& b) { b[0] = 'X'; }, "bad magic refused");
    refused([](auto& b) { b[8] = 2; }, "bad abi refused");
    refused([](auto& b) { b.pop_back(); }, "short block refused");
    refused([&](auto& b) { put(b, first, 0.5); }, "first piece not at 0 refused");
    refused([&](auto& b) { put(b, first + sc::kPieceBytes, 0.2); }, "gap refused");
    refused([&](auto& b) { put(b, first + 16, 4.5); }, "speed above 4x refused");
    refused([&](auto& b) { put(b, first + 16, 0.01); }, "speed below 0.05x refused");
    refused([&](auto& b) { put(b, first + sc::kPieceBytes + 32, 7.0); }, "out0 mismatch refused");
    refused([&](auto& b) { put(b, 24, compiled.out_duration() + 1e-6); },
            "output duration mismatch refused");
    refused([&](auto& b) { put(b, 16, 11.0); }, "shot duration mismatch refused");
    refused([&](auto& b) {
        put(b, first + 16, std::numeric_limits<double>::quiet_NaN());
    }, "non-finite speed refused");
}

void test_valid_action() {
    auto pose = [](double a, double b = 0, double c = 0, double d = 0, double e = 0, double f = 0,
                   double g = 0) {
        return std::vector<double>{a, b, c, d, e, f, g};
    };
    require(sc::valid_action(0, pose(0, 2.5, 0, 1).data()), "add keeping the curve");
    require(sc::valid_action(0, pose(0, 2.5, 0.25, 2).data()), "add with a speed");
    require(!sc::valid_action(1, pose(0, 2.5, 0, 1).data()), "add uses value 0");
    require(!sc::valid_action(0, pose(0, -1, 0, 1).data()), "negative time refused");
    require(!sc::valid_action(0, pose(0, 1, 5, 1).data()), "add speed above 4x refused");
    require(!sc::valid_action(0, pose(0, 1, 0, 3).data()), "unknown ease refused");
    require(sc::valid_action(3, pose(1, 2.0, 0.5).data()), "edit");
    require(sc::valid_action(3, pose(1, 2.0, 0.5, 0, 0, 0, 1).data()), "edit merging");
    require(!sc::valid_action(3, pose(1, 2.0, 0.5, 0, 0, 0, 2).data()), "merge flag is 0 / 1");
    require(!sc::valid_action(64, pose(1, 2.0, 0.5).data()), "index past 63 refused");
    require(!sc::valid_action(2.5, pose(1, 2.0, 0.5).data()), "fractional index refused");
    require(sc::valid_action(2, pose(2, 2).data()), "ease");
    require(!sc::valid_action(2, pose(2, 3).data()), "ease id past Step refused");
    require(sc::valid_action(4, pose(3).data()), "delete");
    require(!sc::valid_action(4, pose(3, 1).data()), "delete carries no payload");
    require(sc::valid_action(0, pose(4).data()), "reset");
    require(!sc::valid_action(1, pose(4).data()), "reset uses value 0");
    require(!sc::valid_action(0, pose(5).data()), "unknown op refused");
    require(!sc::valid_action(std::numeric_limits<double>::quiet_NaN(), pose(4).data()),
            "non-finite value refused");
    require(!sc::valid_action(0, nullptr), "missing pose refused");
}

void test_shot_timing_decode() {
    static_assert(sizeof(shot_timing::WireBlock) == 1200, "DLYTME01 is 1,200 bytes");
    static_assert(shot_timing::kWireOffset == 2273792, "DLYTME01 offset");
    shot_timing::WireBlock raw{};
    std::memcpy(raw.magic, shot_timing::kWireMagic, 8);
    raw.sequence = 6;
    raw.abi = shot_timing::kWireAbi;
    raw.cut_count = 2;
    raw.key_count = 2;
    raw.shot_duration = 10.0;
    raw.out_duration = 12.5;
    raw.blends[0] = {0.0f, 0.0f, 1u};
    raw.blends[1] = {1.0f, 0.5f, 3u};
    raw.keys[0] = {1.0f, 0.5f, 1u};
    raw.keys[1] = {4.0f, 2.0f, 2u};
    shot_timing::Config config;
    require(shot_timing::decode(raw, config), "DLYTME01 decodes");
    require(config.cut_count == 2 && config.blends[1].blend == 1.0f &&
                config.blends[1].effective == 0.5f && config.blends[1].ease == 3u,
            "blends decoded");
    require(config.keys.size() == 2 && config.keys[1].time == 4.0 && config.keys[1].speed == 2.0 &&
                config.keys[1].ease == 2u,
            "keys decoded");
    require(config.shot_duration == 10.0 && config.out_duration == 12.5, "durations decoded");
    const sc::Map map = config.map();
    require(!map.empty() && near(map.speed_at(1.0), 0.5), "Config::map follows the keys");
    auto refused = [&](auto edit, const char* message) {
        shot_timing::WireBlock bad = raw;
        edit(bad);
        shot_timing::Config out;
        require(!shot_timing::decode(bad, out), message);
    };
    refused([](auto& b) { b.magic[0] = 'X'; }, "bad magic refused");
    refused([](auto& b) { b.sequence = 7; }, "odd sequence refused");
    refused([](auto& b) { b.abi = 2; }, "bad abi refused");
    refused([](auto& b) { b.flags = 1; }, "flags refused");
    refused([](auto& b) { b.reserved = 1; }, "reserved refused");
    refused([](auto& b) { b.cut_count = 33; }, "too many cuts refused");
    refused([](auto& b) { b.key_count = 65; }, "too many keys refused");
    refused([](auto& b) { b.blends[1].blend_s = 5.5f; }, "blend above 5 s refused");
    refused([](auto& b) { b.blends[1].effective_s = 1.5f; }, "effective above blend refused");
    refused([](auto& b) { b.blends[1].ease = 4u; }, "blend ease refused");
    refused([](auto& b) { b.keys[1].time_s = 1.005f; }, "keys closer than the gap refused");
    refused([](auto& b) { b.keys[1].speed = 4.5f; }, "key speed refused");
    refused([](auto& b) { b.keys[1].ease = 3u; }, "key ease refused");
    refused([](auto& b) { b.out_duration = -1.0; }, "negative duration refused");
    // No keys: an empty map (callers keep the constant-speed code).
    raw.key_count = 0;
    require(shot_timing::decode(raw, config) && config.map().empty(), "no keys, no map");
}

void test_stage_clock() {
    sc::Map map;
    map.compile(kCurveA, 4, 10, 1.0);
    dolly::stage::Clock clock;
    clock.start(0.0, 100.0);
    require(near(clock.advance_mapped(0.0, 105.0, map, 0), map.shot_time(5.0)),
            "real-time phase through the curve");
    // Fixed steps rebase on the current phase and stay in closed form.
    const double base = map.shot_time(5.0);
    double phase = base;
    for (int step = 0; step <= 120; ++step) {
        phase = clock.advance_mapped(phase, 0.0, map, 60);
        require(std::fabs(phase - map.shot_time(map.out_time(base) + step / 60.0)) <= 1e-9,
                "fixed-step phase through the curve");
    }
}
}  // namespace

int main() {
    try {
        test_golden_vectors();
        test_round_trip_and_advance();
        test_load();
        test_valid_action();
        test_shot_timing_decode();
        test_stage_clock();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "speed_curve_tests: %s\n", error.what());
        return 1;
    }
    std::puts("speed_curve_tests: ok");
    return 0;
}
