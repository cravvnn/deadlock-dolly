// Multi-camera cut switcher: the DLYCUT01 decode, the scene_anim_camera /
// scene_anim_cut payload rules shared with dolly.camera_cuts.valid_action, and
// the dock's time helpers.
#include "dolly_camera_cuts.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace cc = dolly::camera_cuts;

namespace {
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

cc::WireBlock block() {
    cc::WireBlock raw{};
    std::memcpy(raw.magic, cc::kWireMagic, sizeof(raw.magic));
    raw.sequence = 4;
    raw.abi = cc::kWireAbi;
    raw.active = 1;
    raw.camera_mask = 0b111;
    raw.cut_count = 2;
    raw.keys[0] = 3;
    raw.keys[1] = 2;
    raw.keys[2] = 0;
    raw.keys[5] = 9;  // not a camera: dropped
    std::snprintf(raw.names[0], cc::kNameBytes, "Cam A");
    std::snprintf(raw.names[1], cc::kNameBytes, "Wide");
    std::snprintf(raw.names[2], cc::kNameBytes, "Cam C");
    raw.cuts[0] = {1, 0.5f, 1.0f};
    raw.cuts[1] = {2, 2.0f, 1.0f};
    return raw;
}

void test_decode() {
    cc::Config config;
    require(cc::decode(block(), config), "A valid DLYCUT01 block was rejected");
    require(config.sequence == 4 && config.active == 1 && config.camera_count() == 3 &&
                config.multicam() && config.cuts.size() == 2,
            "DLYCUT01 header decoded wrong");
    require(config.keys[0] == 3 && config.keys[1] == 2 && config.keys[5] == 0,
            "Key counts of missing cameras leaked through");
    require(std::strcmp(config.name(1), "Wide") == 0 && std::strcmp(config.name(6), "Cam") == 0,
            "Camera names decoded wrong");
    require(config.next_free() == 3, "next_free skipped a free id");
    // Every header field fails closed.
    auto expect_reject = [](cc::WireBlock raw, const char* message) {
        cc::Config out;
        require(!cc::decode(raw, out), message);
    };
    auto raw = block();
    raw.magic[7] = '2';
    expect_reject(raw, "Wrong magic accepted");
    raw = block();
    raw.abi = 2;
    expect_reject(raw, "Unknown ABI accepted");
    raw = block();
    raw.sequence = 5;
    expect_reject(raw, "Odd (torn) sequence accepted");
    raw = block();
    raw.flags = 1;
    expect_reject(raw, "Stray flags accepted");
    raw = block();
    raw.camera_mask = 0b110;
    expect_reject(raw, "A shot without Cam A accepted");
    raw = block();
    raw.camera_mask = 0x1ff;
    expect_reject(raw, "A ninth camera accepted");
    raw = block();
    raw.active = 4;
    expect_reject(raw, "An active camera that does not exist accepted");
    raw = block();
    raw.cut_count = 33;
    expect_reject(raw, "Too many cuts accepted");
    raw = block();
    raw.cuts[1].cam_id = 6;
    expect_reject(raw, "A cut to a missing camera accepted");
    raw = block();
    raw.cuts[1].start = 1.2f;
    expect_reject(raw, "Overlapping cuts accepted");
    raw = block();
    raw.cuts[0].duration = 0.01f;
    expect_reject(raw, "A cut under the minimum length accepted");
    raw = block();
    raw.cuts[0].start = std::numeric_limits<float>::quiet_NaN();
    expect_reject(raw, "A non-finite cut accepted");
    raw = block();
    raw.cuts[0].start = -1.0f;
    expect_reject(raw, "A negative cut accepted");
    // Unterminated names are cut at the field.
    raw = block();
    std::memset(raw.names[1], 'x', cc::kNameBytes);
    cc::Config out;
    require(cc::decode(raw, out) && std::strlen(out.name(1)) == cc::kNameBytes - 1,
            "An unterminated camera name ran past its field");
    // A lone Cam A without cuts is the default single-camera shot.
    raw = block();
    raw.camera_mask = 1;
    raw.active = 0;
    raw.cut_count = 0;
    require(cc::decode(raw, out) && !out.multicam(), "A single-camera block reads as multicam");
}

void test_time_helpers() {
    cc::Config config;
    require(cc::decode(block(), config), "Fixture rejected");
    // A strip owns its end unless the next starts there.
    require(config.cut_at(0.2) == -1 && config.cut_at(0.5) == 0 && config.cut_at(2.0) == 1 &&
                config.cut_at(1.9) == -1 && config.cut_at(3.0) == 1 && config.cut_at(3.1) == -1,
            "cut_at disagrees with Project.cut_at");
    config.cuts[1].start = 2.0f;
    config.cuts[0].duration = 1.5f;  // ends at 2.0, where the next starts
    require(config.cut_at(2.0) == 1, "A cut kept the boundary the next cut starts at");
    double low = 0, high = 0;
    cc::Config gap;
    require(cc::decode(block(), gap), "Fixture rejected");
    gap.free_span(1.8, low, high);
    require(std::abs(low - 1.5) < 1e-6 && std::abs(high - 2.0) < 1e-6,
            "free_span did not find the 1.5..2.0 gap");
    gap.free_span(0.1, low, high);
    require(low == 0.0 && std::abs(high - 0.5) < 1e-6, "free_span before the first cut is wrong");
    gap.free_span(5.0, low, high);
    require(std::abs(low - 3.0) < 1e-6 && high == cc::kTimeLimit,
            "free_span after the last cut is wrong");
}

void test_valid_action() {
    double pose[7]{};
    // scene_anim_camera: op only.
    for (double op : {0.0, 1.0, 2.0}) {
        pose[0] = op;
        require(cc::valid_action(0, 3, pose), "A camera op was rejected");
    }
    pose[0] = 3;
    require(!cc::valid_action(0, 3, pose), "A rename without a name accepted");
    pose[0] = 4;
    require(!cc::valid_action(0, 3, pose), "An unknown camera op accepted");
    pose[0] = 0;
    require(!cc::valid_action(0, 8, pose) && !cc::valid_action(0, -1, pose) &&
                !cc::valid_action(0, 1.5, pose),
            "An out-of-range camera id accepted");
    pose[3] = 1;
    require(!cc::valid_action(0, 1, pose), "Stray camera payload accepted");
    pose[3] = 0;
    // scene_anim_cut add / edit.
    double add[7]{0, 1.25, 2.0, 0, 0, 0, 0};
    require(cc::valid_action(1, 1, add), "A cut add was rejected");
    add[2] = 0.01;
    require(!cc::valid_action(1, 1, add), "A cut under the minimum accepted");
    add[2] = 2.0;
    add[6] = 1;
    require(!cc::valid_action(1, 1, add), "A merged add accepted");
    add[0] = 1;
    require(cc::valid_action(1, 0, add), "A merged cut edit was rejected");
    add[6] = 2;
    require(!cc::valid_action(1, 0, add), "A bad merge flag accepted");
    add[6] = 0;
    add[1] = -1;
    require(!cc::valid_action(1, 0, add), "A negative cut start accepted");
    add[1] = std::numeric_limits<double>::infinity();
    require(!cc::valid_action(1, 0, add), "A non-finite cut start accepted");
    // switch / split / delete.
    double op[7]{2, 7, 0, 0, 0, 0, 0};
    require(cc::valid_action(1, 31, op), "A cut switch was rejected");
    op[1] = 8;
    require(!cc::valid_action(1, 31, op), "A switch to camera 8 accepted");
    op[1] = 1.5;
    require(!cc::valid_action(1, 31, op), "A fractional camera accepted");
    double split[7]{3, 2.5, 0, 0, 0, 0, 0};
    require(cc::valid_action(1, 0, split), "A cut split was rejected");
    // pose[2] = 1 + the second half's camera (0 keeps it).
    split[2] = 2;
    require(cc::valid_action(1, 0, split), "A split switching its second half was rejected");
    split[2] = 9;
    require(!cc::valid_action(1, 0, split), "A split to camera 8 accepted");
    split[2] = 1.5;
    require(!cc::valid_action(1, 0, split), "A fractional split camera accepted");
    split[2] = 1;
    split[3] = 1;
    require(!cc::valid_action(1, 0, split), "Stray split payload accepted");
    double del[7]{4, 0, 0, 0, 0, 0, 0};
    require(cc::valid_action(1, 0, del) && !cc::valid_action(1, 32, del),
            "Cut delete range is wrong");
    // Op 5: the cut's incoming blend (seconds, ease id, optional merge flag).
    double blend[7]{5, 0.5, 1, 0, 0, 0, 0};
    require(cc::valid_action(1, 0, blend), "A cut blend was rejected");
    blend[1] = 0;
    blend[2] = 3;
    require(cc::valid_action(1, 31, blend), "A hard cut with ease out was rejected");
    blend[6] = 1;
    require(cc::valid_action(1, 0, blend), "A merged blend was rejected");
    blend[6] = 2;
    require(!cc::valid_action(1, 0, blend), "A bad blend merge flag accepted");
    blend[6] = 0;
    blend[1] = 5.01;
    require(!cc::valid_action(1, 0, blend), "A blend over 5 s accepted");
    blend[1] = -0.1;
    require(!cc::valid_action(1, 0, blend), "A negative blend accepted");
    blend[1] = 1;
    blend[2] = 4;
    require(!cc::valid_action(1, 0, blend), "Blend ease 4 accepted");
    blend[2] = 1.5;
    require(!cc::valid_action(1, 0, blend), "A fractional blend ease accepted");
    blend[2] = 1;
    blend[3] = 1;
    require(!cc::valid_action(1, 0, blend), "Stray blend payload accepted");
    require(cc::kCutBlend == 5 && cc::kCutOps == 6, "Cut op ids moved");
    del[0] = 6;
    require(!cc::valid_action(1, 0, del), "An unknown cut op accepted");
    require(!cc::valid_action(2, 0, del) && !cc::valid_action(1, 0, nullptr),
            "An unknown action kind or a missing pose accepted");
}

void test_plus_cut() {
    cc::Config config;
    require(cc::decode(block(), config), "A valid DLYCUT01 block was rejected");
    // Cuts: Wide (1) 0.5..1.5, Cam C (2) 2.0..3.0; editing Wide.
    require(cc::next_camera(config, 0) == 1 && cc::next_camera(config, 2) == 0,
            "next_camera does not cycle the shot's cameras");
    // Inside a strip: split it, the second half to the next camera.
    auto plan = cc::plan_plus_cut(config, 1.0, 4.0);
    require(plan.ok && plan.split && plan.value == 0 && plan.pose[0] == cc::kCutSplit &&
                plan.pose[1] == 1.0 && plan.pose[2] == 3.0 &&
                cc::valid_action(1, plan.value, plan.pose),
            "+ Cut inside a strip did not split it to the next camera");
    plan = cc::plan_plus_cut(config, 2.5, 4.0);
    require(plan.ok && plan.split && plan.value == 1 && plan.pose[2] == 1.0,
            "+ Cut did not cycle back to Cam A");
    // Too close to a strip's edge: nothing.
    require(!cc::plan_plus_cut(config, 1.48, 4.0).ok, "+ Cut split beside a strip's edge");
    // In a gap or right at a strip's end: a new strip of the edited camera.
    plan = cc::plan_plus_cut(config, 1.5, 4.0);
    require(plan.ok && !plan.split && plan.value == 1 && plan.pose[0] == cc::kCutAdd &&
                plan.pose[1] == 1.5 && std::abs(plan.pose[2] - 0.5) < 1e-9 &&
                cc::valid_action(1, plan.value, plan.pose),
            "+ Cut in the gap did not fill it with the edited camera");
    plan = cc::plan_plus_cut(config, 3.0, 4.0);
    require(plan.ok && !plan.split && plan.pose[1] == 3.0 && plan.pose[2] == 1.0,
            "+ Cut at the last strip's end did not add a strip");
    // A full shot has no room left.
    config.cuts.assign(cc::kMaxCuts, cc::Cut{0, 0.0f, 0.1f});
    require(!cc::plan_plus_cut(config, 50.0, 60.0).ok, "+ Cut ignored the cut limit");
    require(!cc::plan_plus_cut(config, std::nan(""), 4.0).ok, "+ Cut accepted a NaN time");
}

void test_frustum_tag() {
    cc::Config config;
    require(cc::decode(block(), config), "A valid DLYCUT01 block was rejected");
    char tag[24];
    // Wide plays 0.5..1.5; Cam C (no keys) 2..3 falls back to Cam A;
    // uncovered time plays Cam A; solo shows the edited camera (Wide).
    require(cc::playback_camera(config, 1.0, false) == 1 &&
                cc::playback_camera(config, 2.5, false) == 0 &&
                cc::playback_camera(config, 0.2, false) == 0 &&
                cc::playback_camera(config, 2.5, true) == 1,
            "playback_camera does not mirror Project.playback_camera_at");
    cc::frustum_tag(&config, 1.0, false, tag, sizeof(tag));
    require(std::strcmp(tag, "WIDE") == 0, "The frustum tag is not the upper-cased name");
    cc::frustum_tag(&config, 0.2, false, tag, sizeof(tag));
    require(std::strcmp(tag, "CAM A") == 0, "The frustum tag missed Cam A");
    cc::frustum_tag(nullptr, 0.2, false, tag, sizeof(tag));
    require(std::strcmp(tag, "CAM") == 0, "A single-camera shot's tag is not CAM");
    cc::Config single;
    cc::frustum_tag(&single, 0.2, false, tag, sizeof(tag));
    require(std::strcmp(tag, "CAM") == 0, "A default Cam A shot's tag is not CAM");
    char tiny[3];
    cc::frustum_tag(&config, 1.0, false, tiny, sizeof(tiny));
    require(std::strcmp(tiny, "WI") == 0, "The frustum tag overflowed its buffer");
}
}  // namespace

// Camera rename: the name rides in pose[1..6] as six little-endian words.
void test_names() {
    require(cc::kCameraRename == 3 && cc::kCameraOps == 4 && cc::kNameWords == 6 &&
                cc::kNameMaxBytes == 23,
            "Rename is camera op 3 with a 23-byte name");
    double words[cc::kNameWords]{};
    require(cc::encode_name("Wide", words), "A short name was refused");
    require(words[0] == double(0x65646957u) && words[1] == 0 && words[5] == 0,
            "Name words are little-endian and zero padded");
    char back[cc::kNameBytes]{};
    require(cc::decode_name(words, back) && std::strcmp(back, "Wide") == 0,
            "A name did not round-trip");
    // Exactly 23 bytes fit; 24 do not.
    require(cc::encode_name("ABCDEFGHIJKLMNOPQRSTUVW", words) && cc::decode_name(words, back) &&
                std::strcmp(back, "ABCDEFGHIJKLMNOPQRSTUVW") == 0,
            "A 23-byte name was refused");
    require(!cc::encode_name("ABCDEFGHIJKLMNOPQRSTUVWX", words), "A 24-byte name accepted");
    // UTF-8: a two-byte character survives; a broken sequence does not.
    require(cc::encode_name("Cam \xC3\xA9", words) && cc::decode_name(words, back) &&
                std::strcmp(back, "Cam \xC3\xA9") == 0,
            "A UTF-8 name did not round-trip");
    require(!cc::encode_name("Cam \xC3", words), "A truncated UTF-8 name accepted");
    require(!cc::encode_name("", words) && !cc::encode_name("   ", words),
            "An empty or blank name accepted");
    require(!cc::encode_name("Tab\tName", words) && !cc::encode_name("Del\x7F", words),
            "A control character accepted");
    // Words beyond 32 bits, fractions or bytes after the terminator are refused.
    double bad[cc::kNameWords]{};
    bad[0] = 4294967296.0;
    require(!cc::decode_name(bad, back), "A word beyond 32 bits accepted");
    bad[0] = 65.5;
    require(!cc::decode_name(bad, back), "A fractional word accepted");
    bad[0] = double(0x00410041u); // "A\0A": a byte after the end
    require(!cc::decode_name(bad, back), "Bytes after the terminator accepted");
    double pose[7]{};
    pose[0] = cc::kCameraRename;
    require(cc::encode_name("Close-up", pose + 1) && cc::valid_action(0, 2, pose),
            "A rename was rejected");
}

int main() {
    try {
        test_decode();
        test_names();
        test_time_helpers();
        test_valid_action();
        test_plus_cut();
        test_frustum_tag();
        std::puts("Native camera cut tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
