#include "dolly_live_take.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace {
int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}
} // namespace

int main() {
    using namespace dolly::live_take;

    // 1. Start & stop request parsing.
    {
        LiveTakeStartRequest req{};
        const char* txt =
            "id=42\n"
            "sample_hz=30\n"
            "max_samples=1800\n"
            "capture_vfx=1\n"
            "target_model=models/heroes_wip/abrams/abrams.vmdl_c\n"
            "output_path=C:\\temp\\take_42.json\n"
            "offsets=816,48,200,212,2696,4376,64,72\n";
        check(parse_start_request(txt, req), "parse_start_request valid");
        check(req.id == 42, "start id");
        check(req.sample_hz == 30, "start sample_hz");
        check(req.max_samples == 1800, "start max_samples");
        check(req.capture_vfx, "start capture_vfx");
        check(!req.solve_against_idle, "default dense mode solves against bind");
        check(req.target_model == "models/heroes_wip/abrams/abrams.vmdl_c", "start target_model");
        check(req.has_offsets && req.offsets[0] == 816 && req.offsets[7] == 72, "start offsets");

        LiveTakeStartRequest pose_req{};
        check(parse_start_request("id=44\nbake_mode=pose_keys\noutput_path=C:\\temp\\t.json\n",
                                  pose_req) &&
                  pose_req.solve_against_idle,
              "parse bake_mode=pose_keys sets solve_against_idle");

        LiveTakeStopRequest stop{};
        check(parse_stop_request("id=42\ncancel=0\n", stop), "parse_stop_request bake");
        check(stop.id == 42 && !stop.cancel, "stop bake fields");
        check(parse_stop_request("id=43\ncancel=1\n", stop), "parse_stop_request cancel");
        check(stop.id == 43 && stop.cancel, "stop cancel fields");
    }

    // 2. .vpcf normalization & ambient filtering.
    {
        char out[kVfxPathCap]{};
        check(normalize_vpcf_path("particles\\abilities\\dynamo\\Dynamo_Singularity.vpcf_c",
                                  out, sizeof(out)),
              "normalize compiled backslash vpcf");
        check(std::string(out) == "particles/abilities/dynamo/dynamo_singularity.vpcf",
              "normalized vpcf canonical form");

        check(!normalize_vpcf_path("particles/error/error.vpcf", out, sizeof(out)),
              "reject error.vpcf");
        check(!normalize_vpcf_path("particles/deadlock_cine/rain.vpcf", out, sizeof(out)),
              "reject dolly weather vpcf");
        check(!normalize_vpcf_path("particles/environment/dust.vpcf", out, sizeof(out)),
              "reject environment ambient vpcf");
        check(!normalize_vpcf_path("particles/../secret.vpcf", out, sizeof(out)),
              "reject path traversal");
        check(!normalize_vpcf_path("models/heroes_wip/abrams/abrams.vmdl_c", out, sizeof(out)),
              "reject non-particle resource");
    }

    // 3. JSON serialization with frames, solved bones, and live VFX.
    {
        LiveTakeCapture cap{};
        cap.request.id = 99;
        cap.request.sample_hz = 30;
        cap.pawn_model_path = "models/heroes_wip/abrams/abrams.vmdl_c";
        cap.solved_skeleton_path = "models/heroes_wip/abrams/abrams.vmdl_c";
        cap.hero.frames.resize(1);
        cap.hero.frame_count = 1;
        auto& f = cap.hero.frames[0];
        f.time_s = 0.25;
        f.origin[0] = 100.0f;
        f.origin[1] = -50.0f;
        f.origin[2] = 12.0f;
        f.angles[1] = 90.0f;
        f.has_root = true;
        f.root_pos[0] = 2.5f;
        f.root_pos[1] = -1.25f;
        f.root_pos[2] = -18.0f;
        dolly::rig::BoneOverride ov{};
        ov.key = 0x9234abcdU;
        ov.angles = {12.5f, -3.0f, 1.25f};
        f.pose_bones.push_back(ov);
        cap.eye_z.push_back(64.0f);

        cap.vfx_events.resize(1);
        cap.vfx_count = 1;
        auto& ev = cap.vfx_events[0];
        std::snprintf(ev.path, sizeof(ev.path),
                      "particles/weapon_fx/abrams/abrams_muzzle_flash.vpcf");
        ev.start_s = 0.25;
        ev.end_s = 0.45;
        ev.attached_to_hero = true;
        ev.cp0[0] = 110.0f;
        ev.cp0[1] = -40.0f;
        ev.cp0[2] = 58.0f;
        ev.has_cp1 = true;
        ev.cp1[0] = 350.0f;
        ev.cp1[1] = -40.0f;
        ev.cp1[2] = 60.0f;
        ev.key_count = 1;
        ev.keys[0].time_s = 0.25f;
        ev.keys[0].cp0[0] = 110.0f;

        const std::string json = serialize_capture_json(cap);
        check(json.find("\"request_id\":99") != std::string::npos, "json request_id");
        check(json.find("\"root_pos\":[2.500,-1.250,-18.000]") != std::string::npos,
              "json root_pos serialized");
        check(json.find("\"9234abcd\"") != std::string::npos, "json bone hash");
        check(json.find("abrams_muzzle_flash.vpcf") != std::string::npos, "json vfx path");
        check(json.find("\"attached\":true") != std::string::npos, "json vfx attached");
        check(json.find("\"cp1\":[350.000") != std::string::npos, "json vfx cp1");
    }

    if (g_failures) {
        std::fprintf(stderr, "live_take_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("live_take_tests: OK\n");
    return 0;
}
