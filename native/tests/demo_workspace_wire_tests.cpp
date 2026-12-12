// DLYDWS01 replay loop region and bookmark block (B-12): the byte layout
// Python packs ("<8s8I8I2I" header, "<IBBH32s" rows), the golden block both
// suites compare, every decode rejection, the SetDemoMarker label packing and
// action payloads of SetLoopIn .. DismissDemoResume (233..241), and the
// transport's pure bracket-handle geometry.
#include "dolly_demo_workspace_wire.hpp"
#include "dolly_editor.hpp"
#include "dolly_protocol.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace dolly;
namespace dw = ::demo_workspace_wire;

int checks = 0;
void require(bool condition, const char* message) {
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}

// dolly/demo_workspace_wire.golden(): 1,360 bytes, the first 160 below, the
// rest zero.
constexpr const char* kGoldenHead =
    "444c59445753303102000000010000002f0100000700000000c8000080cf00000000000002000000"
    "db000000dd0000004c0004004c0002004d000000000000000000000000000000800700000000000080"
    "ca0000020000005465616d666967687420756c740000000000000000000000000000000000000014cd"
    "0000000000006162636465666768696a6b6c6d6e6f707172737475767778797a303132333435";

std::vector<unsigned char> golden_bytes() {
    std::vector<unsigned char> out(sizeof(dw::Wire), 0);
    const std::string hex = kGoldenHead;
    require(hex.size() == 320, "golden head is 160 bytes");
    for (std::size_t i = 0; i < 160; ++i)
        out[i] = static_cast<unsigned char>(std::stoul(hex.substr(i * 2, 2), nullptr, 16));
    return out;
}

dw::Snapshot golden_snapshot() {
    dw::Snapshot s;
    s.flags = dw::kFlagAvailable | dw::kFlagHasIn | dw::kFlagHasOut | dw::kFlagLoopOn |
              dw::kFlagSeamless | dw::kFlagRangeOk;
    s.revision = 7;
    s.in_tick = 51200;
    s.out_tick = 53120;
    s.marker_count = 2;
    s.keys[0] = 0xDB;
    s.keys[1] = 0xDD;
    s.keys[2] = 0x4C | (4u << 16);
    s.keys[3] = 0x4C | (2u << 16);
    s.keys[4] = 0x4D;
    s.range_ticks = 1920;
    s.markers[0].tick = 51840;
    s.markers[0].color = 2;
    dw::fit_label("Teamfight ult", s.markers[0].label);
    s.markers[1].tick = 52500;
    s.markers[1].color = 0;
    dw::fit_label("abcdefghijklmnopqrstuvwxyz012345", s.markers[1].label);
    return s;
}

dw::Wire wire_of(const std::vector<unsigned char>& bytes) {
    dw::Wire w{};
    require(bytes.size() == sizeof(w), "block size");
    std::memcpy(&w, bytes.data(), sizeof(w));
    return w;
}

void test_layout() {
    static_assert(sizeof(dw::Wire) == 1360 && sizeof(dw::WireMarker) == 40, "block sizes");
    static_assert(offsetof(dw::Wire, keys) == 40 && offsetof(dw::Wire, markers) == 80 &&
                      offsetof(dw::Wire, range_ticks) == 72 && offsetof(dw::Wire, reserved) == 76,
                  "header offsets");
    static_assert(offsetof(dw::WireMarker, tick) == 0 && offsetof(dw::WireMarker, color) == 4 &&
                      offsetof(dw::WireMarker, flags) == 5 &&
                      offsetof(dw::WireMarker, reserved) == 6 &&
                      offsetof(dw::WireMarker, label) == 8,
                  "row offsets");
    static_assert(kEditorDemoWorkspaceOffset == 2294784 &&
                      kEditorDemoWorkspaceOffset == kEditorFxFilterOffset + 13312 &&
                      kEditorStageFxCpOffset == 2297856 &&
                      kEditorStageConstraintsOffset == 2314240 && kMappingBytes == 2330624,
                  "DLYDWS01 sits in the FX page tail; DLYFX002 and DLYCON01 follow after 2,297,856");
    static_assert(kEditorDemoWorkspaceOffset + sizeof(dw::Wire) <= kMappingBytes,
                  "the block fits the mapping");
    static_assert(unsigned(EditorAction::SetLoopIn) == 233 &&
                      unsigned(EditorAction::SetLoopOut) == 234 &&
                      unsigned(EditorAction::ToggleLoopRegion) == 235 &&
                      unsigned(EditorAction::ClearLoopRegion) == 236 &&
                      unsigned(EditorAction::SetLoopRange) == 237 &&
                      unsigned(EditorAction::SetDemoMarker) == 238 &&
                      unsigned(EditorAction::RemoveDemoMarker) == 239 &&
                      unsigned(EditorAction::SetExportLoopRange) == 240 &&
                      unsigned(EditorAction::DismissDemoResume) == 241 &&
                      unsigned(kEditorActionLast) >= 241,
                  "demo loop actions are appended after 232");
    static_assert(editor_action_accepts_pose(EditorAction::SetLoopRange) &&
                      editor_action_accepts_pose(EditorAction::SetDemoMarker) &&
                      !editor_action_accepts_pose(EditorAction::SetLoopIn) &&
                      !editor_action_accepts_pose(EditorAction::SetLoopOut) &&
                      !editor_action_accepts_pose(EditorAction::ToggleLoopRegion) &&
                      !editor_action_accepts_pose(EditorAction::ClearLoopRegion) &&
                      !editor_action_accepts_pose(EditorAction::RemoveDemoMarker) &&
                      !editor_action_accepts_pose(EditorAction::SetExportLoopRange) &&
                      !editor_action_accepts_pose(EditorAction::DismissDemoResume),
                  "only SetLoopRange and SetDemoMarker carry a pose");
    static_assert(kReplayKeyCount == 5 && kSceneKeyCount <= kReplayKeyMaskShift &&
                      replay_key_mask_bit(ReplayKey::AddMarker) == (1u << 28),
                  "replay chords share the yield mask above the scene keys");
    require(dw::kDefaultKeys[0] == 0xDB && dw::kDefaultKeys[1] == 0xDD &&
                dw::kDefaultKeys[2] == (0x4Cu | (4u << 16)) &&
                dw::kDefaultKeys[3] == (0x4Cu | (2u << 16)) && dw::kDefaultKeys[4] == 0x4D,
            "default chords are [, ], Shift+L, Alt+L, M");
    require(dw::kMarkerRgb[0] == 0xF5A64C && dw::kMarkerRgb[1] == 0xFF727A &&
                dw::kMarkerRgb[2] == 0x65B5FF && dw::kMarkerRgb[7] == 0xC8CCD4,
            "bookmark palette");
}

void test_golden() {
    const auto bytes = golden_bytes();
    // Build the same block from fields.
    const dw::Wire built = dw::encode(golden_snapshot(), 2);
    require(std::memcmp(&built, bytes.data(), sizeof(built)) == 0,
            "encode() does not reproduce the Python golden block");
    // Parse it.
    const auto s = dw::decode(wire_of(bytes));
    require(s.has_value(), "the golden block did not decode");
    require(s->sequence == 2 && s->flags == 0x12F && s->revision == 7 && s->in_tick == 51200 &&
                s->out_tick == 53120 && s->resume_tick == 0 && s->marker_count == 2 &&
                s->range_ticks == 1920,
            "golden header fields");
    require(s->available() && s->has_in() && s->has_out() && s->complete() && s->loop_on() &&
                !s->loop_held() && s->seamless() && !s->resume() && !s->range_on() &&
                s->range_ok() && !s->read_only(),
            "golden flag accessors");
    require(s->keys[0] == 0xDB && s->keys[1] == 0xDD && s->keys[2] == (0x4Cu | (4u << 16)) &&
                s->keys[3] == (0x4Cu | (2u << 16)) && s->keys[4] == 0x4D && s->keys[5] == 0 &&
                s->keys[7] == 0,
            "golden chords");
    require(s->markers[0].tick == 51840 && s->markers[0].color == 2 &&
                std::strcmp(s->markers[0].label, "Teamfight ult") == 0,
            "golden first bookmark");
    // The 32-byte label has no terminator in the row and reads exactly 32 bytes.
    require(s->markers[1].tick == 52500 && s->markers[1].color == 0 &&
                std::strlen(s->markers[1].label) == 32 &&
                std::memcmp(s->markers[1].label, "abcdefghijklmnopqrstuvwxyz012345", 32) == 0,
            "an unterminated 32-byte label did not read exactly 32 bytes");
    require(s->marker_at(51840) == &s->markers[0] && s->marker_at(1) == nullptr, "marker_at");
    // Round trip.
    const dw::Wire again = dw::encode(*s, s->sequence);
    require(std::memcmp(&again, bytes.data(), sizeof(again)) == 0, "decode/encode round trip");
    // An unavailable snapshot packs empty, like Python's pack(flags=0).
    dw::Snapshot off = golden_snapshot();
    off.flags = 0;
    const dw::Wire empty = dw::encode(off, 4);
    require(empty.flags == 0 && empty.marker_count == 0 && empty.in_tick == 0 &&
                empty.range_ticks == 0 && dw::decode(empty).has_value() &&
                !dw::decode(empty)->available(),
            "an unavailable block packs empty");
}

void test_rejections() {
    const auto good = golden_bytes();
    auto reject = [&](auto&& mutate, const char* message) {
        dw::Wire w = wire_of(good);
        mutate(w);
        require(!dw::decode(w).has_value(), message);
    };
    reject([](dw::Wire& w) { w.magic[7] = '2'; }, "bad magic accepted");
    reject([](dw::Wire& w) { w.abi = 2; }, "bad ABI accepted");
    reject([](dw::Wire& w) { w.sequence = 3; }, "odd sequence accepted");
    reject([](dw::Wire& w) { w.flags |= 1u << 10; }, "reserved flag bit accepted");
    reject([](dw::Wire& w) { w.flags |= 0x80000000u; }, "high flag bit accepted");
    reject([](dw::Wire& w) { w.marker_count = 33; }, "33 bookmarks accepted");
    reject([](dw::Wire& w) { w.markers[1].color = 8; }, "colour 8 accepted");
    reject([](dw::Wire& w) { w.markers[1].tick = 51000; }, "unsorted bookmarks accepted");
    reject([](dw::Wire& w) { w.markers[1].tick = w.markers[0].tick; }, "duplicate bookmark accepted");
    reject([](dw::Wire& w) { w.out_tick = w.in_tick; }, "out == in accepted");
    reject([](dw::Wire& w) { w.out_tick = w.in_tick - 1; }, "out < in accepted");
    reject([](dw::Wire& w) { w.reserved = 1; }, "non-zero header reserved accepted");
    reject([](dw::Wire& w) { w.markers[0].reserved = 1; }, "non-zero row reserved accepted");
    reject([](dw::Wire& w) { w.markers[0].flags = 1; }, "non-zero row flags accepted");
    {
        dw::Wire zero{};
        require(!dw::decode(zero).has_value(), "a zeroed (unpublished) block decoded");
    }
    // out <= in is only an error when both points are set.
    dw::Wire lone = wire_of(good);
    lone.flags &= ~dw::kFlagHasOut;
    lone.out_tick = 0;
    require(dw::decode(lone).has_value(), "a lone In point was rejected");
    // Rows past marker_count are ignored.
    dw::Wire tail = wire_of(good);
    tail.marker_count = 1;
    tail.markers[1].color = 9;
    require(dw::decode(tail).has_value(), "rows past marker_count were validated");
    // Exactly 32 bookmarks are fine.
    dw::Snapshot full = golden_snapshot();
    full.marker_count = 32;
    for (unsigned i = 0; i < 32; ++i) {
        full.markers[i].tick = 1000 + i * 10;
        full.markers[i].color = std::uint8_t(i % 8);
        dw::fit_label("m", full.markers[i].label);
    }
    require(dw::decode(dw::encode(full, 6)).has_value(), "32 bookmarks were rejected");
}

void test_labels() {
    // 32 UTF-8 bytes (multi-byte code points) through six doubles, exactly.
    const char* text = "\xC3\xA9t\xC3\xA9 \xE2\x9C\x93 Teamfight \xC2\xB7 ult 12"; // 29 bytes
    const char* full = "abcdefghijklmnopqrstuvwxyz012345";
    std::string accents;
    for (int i = 0; i < 16; ++i)
        accents += "\xC3\xA9"; // 32 bytes of two-byte code points
    for (const char* label : {text, full, accents.c_str(), "", "Mark 3"}) {
        double slots[dw::kLabelSlots];
        dw::pack_label_pose(label, slots);
        for (double v : slots)
            require(dw::valid_label_slot(v) && double(std::uint64_t(v)) == v,
                    "a label slot is not an exact integer below 2^48");
        char back[dw::kLabelBytes + 1];
        require(dw::unpack_label_pose(slots, back), "a packed label did not unpack");
        require(std::strcmp(back, label) == 0, "a label did not round-trip");
    }
    // The Python pack_label_pose of the 32-byte label (byte for byte).
    {
        double slots[dw::kLabelSlots];
        dw::pack_label_pose(full, slots);
        const double expected[]{112585661964897.0, 119208602593383.0, 125831543221869.0,
                                132454483850355.0, 56290666642041.0, 13620.0};
        for (unsigned i = 0; i < dw::kLabelSlots; ++i)
            require(slots[i] == expected[i], "label slots differ from Python");
    }
    // Empty label: all zero (the desktop names it "Mark N").
    {
        double slots[dw::kLabelSlots];
        dw::pack_label_pose("", slots);
        for (double v : slots)
            require(v == 0, "an empty label is not all zero");
    }
    // Longer than 32 bytes: cut on a code-point boundary.
    {
        std::string long_label(31, 'a');
        long_label += "\xC3\xA9xyz"; // the 2-byte code point straddles byte 32
        char fitted[dw::kLabelBytes + 1];
        require(dw::fit_label(long_label.c_str(), fitted) == 31 && std::strlen(fitted) == 31,
                "an over-long label was not cut on a code-point boundary");
    }
    // Invalid slots.
    {
        double slots[dw::kLabelSlots]{};
        char back[dw::kLabelBytes + 1];
        slots[0] = 1.5;
        require(!dw::unpack_label_pose(slots, back), "an inexact slot unpacked");
        slots[0] = 281474976710656.0;
        require(!dw::unpack_label_pose(slots, back), "a 2^48 slot unpacked");
        slots[0] = -1;
        require(!dw::unpack_label_pose(slots, back), "a negative slot unpacked");
        slots[0] = std::numeric_limits<double>::quiet_NaN();
        require(!dw::unpack_label_pose(slots, back), "a NaN slot unpacked");
        // 33..36 non-NUL bytes exceed the 32 used.
        for (double& v : slots)
            v = 281474976710655.0; // six 0xFF bytes
        require(!dw::unpack_label_pose(slots, back), "a 36-byte label unpacked");
    }
}

void test_actions() {
    require(dw::valid_loop_point(-1) && dw::valid_loop_point(0) && dw::valid_loop_point(51200) &&
                dw::valid_loop_point(2147483647.0),
            "loop points rejected");
    require(!dw::valid_loop_point(-2) && !dw::valid_loop_point(1.5) &&
                !dw::valid_loop_point(2147483648.0) &&
                !dw::valid_loop_point(std::numeric_limits<double>::infinity()),
            "bad loop points accepted");
    require(dw::valid_toggle(0) && dw::valid_toggle(1) && dw::valid_toggle(2) &&
                !dw::valid_toggle(3) && !dw::valid_toggle(-1) && !dw::valid_toggle(.5),
            "ToggleLoopRegion values");
    require(dw::valid_range(51200, 53120) && dw::valid_range(0, 16) && !dw::valid_range(0, 15) &&
                !dw::valid_range(100, 50) && !dw::valid_range(-1, 100) &&
                !dw::valid_range(10, 100.5),
            "SetLoopRange values");
    double pose[7]{};
    require(dw::valid_marker(51840, pose), "an auto-label marker was rejected");
    pose[0] = 7;
    dw::pack_label_pose("Teamfight ult", *reinterpret_cast<double(*)[6]>(pose + 1));
    require(dw::valid_marker(51840, pose), "a labelled marker was rejected");
    pose[0] = 8;
    require(!dw::valid_marker(51840, pose), "colour 8 accepted");
    pose[0] = 1.5;
    require(!dw::valid_marker(51840, pose), "a fractional colour accepted");
    pose[0] = 1;
    require(!dw::valid_marker(-1, pose) && !dw::valid_marker(1.5, pose), "a bad marker tick accepted");
    pose[6] = 0.25;
    require(!dw::valid_marker(51840, pose), "an inexact label slot accepted");
}

bool disjoint(const dw::Span& a, const dw::Span& b) {
    return a.x1 <= b.x0 || b.x1 <= a.x0;
}

void test_geometry() {
    constexpr float x0 = 71, x1 = 903;
    // Both visible: disjoint at any separation, In left of Out.
    for (float xi = x0; xi <= x1; xi += 7.25f)
        for (float d = 0; xi + d <= x1; d += 0.5f) {
            const auto h = dw::handle_layout(true, xi, true, xi + d, x0, x1);
            require(h.in_hit.valid() && h.out_hit.valid(), "a visible handle has no hit rect");
            require(disjoint(h.in_hit, h.out_hit) && h.in_hit.x1 <= h.out_hit.x0,
                    "handle hit rects overlap");
            require(h.in_edge == 0 && h.out_edge == 0, "visible handles drew a chevron");
            require(h.in_hit.x0 >= x0 - 3 && h.out_hit.x1 <= x1 + 3, "a hit rect leaves the track");
            if (d >= 18) {
                require(std::abs(h.in_hit.x0 - std::max(x0 - 3, xi - 3)) < 1e-3f &&
                            std::abs(h.in_hit.x1 - std::min(x1 + 3, xi + 9)) < 1e-3f &&
                            std::abs(h.out_hit.x0 - std::max(x0 - 3, xi + d - 9)) < 1e-3f,
                        "wide handles are not [xi-3, xi+9] / [xo-9, xo+3]");
            } else {
                require(std::abs((h.in_hit.x1 - h.in_hit.x0) - 12) < 1e-3f ||
                            h.in_hit.x0 <= x0 - 3 + 1e-3f,
                        "a split In rect is not 12 px");
            }
        }
    // Lone points.
    {
        const auto h = dw::handle_layout(true, 400, false, 0, x0, x1);
        require(h.in_hit.valid() && !h.out_hit.valid() && h.in_hit.x0 == 397 && h.in_hit.x1 == 409,
                "a lone In hit rect");
    }
    // Off view: chevrons just outside the ruler, no hit rect.
    {
        const auto h = dw::handle_layout(true, 20, true, 500, x0, x1);
        require(!h.in_hit.valid() && h.in_edge == -1 && h.in_chevron.valid() &&
                    h.in_chevron.x1 <= x0 && h.out_hit.valid() && h.out_edge == 0,
                "an In left of view is not a left chevron");
        require(disjoint(h.in_chevron, h.out_hit), "a chevron overlaps a hit rect");
    }
    {
        const auto h = dw::handle_layout(true, 500, true, 1200, x0, x1);
        require(h.out_edge == 1 && h.out_chevron.x0 >= x1 && !h.out_hit.valid() &&
                    h.in_hit.valid() && disjoint(h.in_hit, h.out_chevron),
                "an Out right of view is not a right chevron");
    }
    {
        // Both off one side: only the nearer chevron.
        const auto left = dw::handle_layout(true, -50, true, 10, x0, x1);
        require(left.in_edge == 0 && left.out_edge == -1 && left.out_chevron.valid() &&
                    !left.in_chevron.valid(),
                "both left of view should keep Out's chevron");
        const auto right = dw::handle_layout(true, 950, true, 1500, x0, x1);
        require(right.in_edge == 1 && right.out_edge == 0 && right.in_chevron.valid() &&
                    !right.out_chevron.valid(),
                "both right of view should keep In's chevron");
        // Both off opposite sides: two chevrons.
        const auto both = dw::handle_layout(true, 0, true, 2000, x0, x1);
        require(both.in_edge == -1 && both.out_edge == 1 && disjoint(both.in_chevron, both.out_chevron),
                "a region spanning the view should show both chevrons");
    }
    // Drag clamps keep out - in >= 16 and stay inside the replay.
    for (std::int64_t out : {200, 1000, 146925})
        for (std::int64_t want : {-5, 0, 1, 150, 184, 185, 199, 200, 500, 200000}) {
            const auto in = dw::clamp_drag_in(want, true, out, 1, 146925);
            require(out - in >= 16 && in >= 1, "clamp_drag_in let the region shrink below 16");
        }
    for (std::int64_t in : {1, 1000, 146000})
        for (std::int64_t want : {-5, 0, 1, 1010, 1015, 1016, 146000, 200000}) {
            const auto out = dw::clamp_drag_out(want, true, in, 1, 146925);
            require(out - in >= 16 && out <= 146925, "clamp_drag_out let the region shrink below 16");
        }
    require(dw::clamp_drag_in(5000, false, 0, 1, 146925) == 5000 &&
                dw::clamp_drag_in(-3, false, 0, 1, 146925) == 1 &&
                dw::clamp_drag_out(999999, false, 0, 1, 146925) == 146925,
            "a lone point clamps only to the replay");
}
} // namespace

int main() {
    try {
        test_layout();
        test_golden();
        test_rejections();
        test_labels();
        test_actions();
        test_geometry();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Demo workspace wire test failed: %s\n", error.what());
        return 1;
    }
    std::printf("Demo workspace wire tests passed (%d checks).\n", checks);
    return 0;
}
