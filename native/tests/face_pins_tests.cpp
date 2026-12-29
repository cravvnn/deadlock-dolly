#include "dolly_rig_face_pins.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace dolly::rig;

namespace {

int gFailures = 0;

void check(bool ok, const char* msg) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    }
}

void test_asymmetric_facelr_and_mirror() {
    std::array<std::int8_t, kDetailCount> start{};
    std::array<std::int8_t, kDetailCount> out{};
    char readout[64]{};

    // Drag Brow L up by +0.5 eye-spans -> Brow L increases, Brow R stays 0!
    check(apply_face_pin_drag(FacePinId::BrowL, start, 0.0f, 0.5f, false, out, readout,
                              sizeof(readout)),
          "BrowL drag succeeds");
    const int brow_l = int(out[std::size_t(Detail::Brows)]) +
                       int(out[std::size_t(Detail::BrowsDelta)]);
    const int brow_r = int(out[std::size_t(Detail::Brows)]) -
                       int(out[std::size_t(Detail::BrowsDelta)]);
    check(brow_l >= 50 && brow_l <= 60, "BrowL moved ~+55%");
    check(std::abs(brow_r) <= 1, "BrowR stayed ~0% during asymmetric BrowL drag");
    check(std::strstr(readout, "Brow L") != nullptr, "Readout names Brow L");

    // Now drag Brow R down while holding Brow L fixed!
    std::array<std::int8_t, kDetailCount> out2{};
    check(apply_face_pin_drag(FacePinId::BrowR, out, 0.0f, -0.4f, false, out2), "BrowR drag");
    const int brow_l2 = int(out2[std::size_t(Detail::Brows)]) +
                        int(out2[std::size_t(Detail::BrowsDelta)]);
    const int brow_r2 = int(out2[std::size_t(Detail::Brows)]) -
                        int(out2[std::size_t(Detail::BrowsDelta)]);
    check(std::abs(brow_l2 - brow_l) <= 1, "BrowL held steady during BrowR drag");
    check(brow_r2 <= -40 && brow_r2 >= -50, "BrowR moved ~-44%");

    // X-Mirror collapses delta to 0 and moves both sides identically!
    std::array<std::int8_t, kDetailCount> mirrored{};
    check(apply_face_pin_drag(FacePinId::BrowL, start, 0.0f, 0.5f, true, mirrored),
          "BrowL mirrored drag");
    check(mirrored[std::size_t(Detail::BrowsDelta)] == 0, "X-Mirror clears BrowsDelta");
    check(mirrored[std::size_t(Detail::Brows)] >= 50, "X-Mirror raises symmetric Brows");

    // Double-click reset on BrowL clears BrowL while preserving BrowR!
    check(reset_face_pin_channels(FacePinId::BrowL, false, out2), "Reset BrowL changed state");
    const int brow_l3 = int(out2[std::size_t(Detail::Brows)]) +
                        int(out2[std::size_t(Detail::BrowsDelta)]);
    const int brow_r3 = int(out2[std::size_t(Detail::Brows)]) -
                        int(out2[std::size_t(Detail::BrowsDelta)]);
    check(std::abs(brow_l3) <= 1, "Reset BrowL zeroes BrowL");
    check(std::abs(brow_r3 - brow_r2) <= 1, "Reset BrowL preserves BrowR");
}

void test_pack_unpack_action() {
    std::array<std::int8_t, kDetailCount> before{};
    std::array<std::int8_t, kDetailCount> after{};
    after[std::size_t(Detail::Brows)] = 28;
    after[std::size_t(Detail::BrowsDelta)] = 27;
    after[std::size_t(Detail::BrowTilt)] = -15;
    after[std::size_t(Detail::Smile)] = 42;
    after[std::size_t(Detail::SmileDelta)] = -12;

    double pose[7]{};
    const std::size_t n = pack_face_pin_action(before, after, 1, pose);
    check(n == 5, "Packed 5 changed face details");
    std::vector<FacePinDelta> decoded;
    int merge = -1;
    check(unpack_face_pin_action(pose, decoded, merge), "Unpacked action 270 cleanly");
    check(merge == 1, "Preserved merge mode");
    check(decoded.size() == 5, "Decoded exact 5 deltas");
    std::array<std::int8_t, kDetailCount> rebuilt = before;
    for (const auto& d : decoded)
        rebuilt[d.detail_id] = d.value;
    check(rebuilt == after, "Rebuilt details match after array bit-for-bit");

    // Reject out-of-range detail values.
    double bad[7]{};
    bad[0] = double(std::uint32_t(std::size_t(Detail::Jaw) + 1u) | (std::uint32_t(10u) << 8));
    bad[4] = 1.0;
    check(!unpack_face_pin_action(bad, decoded, merge), "Rejected negative Jaw (-118)");
}

void test_auto_fade_and_scale() {
    check(face_pin_span_alpha(6.0f, 1.0f) == 0.0f, "Span < 7px hides pins");
    check(face_pin_span_alpha(10.0f, 1.0f) > 0.15f, "Span 10px shows pins at medium shot distance");
    check(face_pin_span_alpha(20.0f, 1.0f) == 1.0f, "Span >= 18px shows pins full alpha");
    const float fwd[3]{1.0f, 0.0f, 0.0f};
    const float head[3]{0.0f, 0.0f, 60.0f};
    const double cam_front[3]{100.0, 0.0, 60.0};
    const double cam_back[3]{-100.0, 0.0, 60.0};
    check(face_pin_facing_alpha(fwd, head, cam_front) == 1.0f, "Front-facing head full alpha");
    check(face_pin_facing_alpha(fwd, head, cam_back) == 0.0f, "Back-facing head hidden");
    const float sc_close = face_pin_scale(240.0f, 1.0f, 1.0f);
    const float sc_mid = face_pin_scale(40.0f, 1.0f, 1.0f);
    check(std::abs(sc_close - 1.25f) < 1e-4f, "Close-up pin scale clamped to 1.25x");
    check(std::abs(sc_mid - 0.70f) < 1e-4f, "Mid-shot pin scale clamped to 0.70x");
}

} // namespace

int main() {
    test_asymmetric_facelr_and_mirror();
    test_pack_unpack_action();
    test_auto_fade_and_scale();
    if (gFailures == 0) {
        std::printf("PASS: face_pins_tests\n");
        return 0;
    }
    return 1;
}
