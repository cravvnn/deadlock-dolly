#include "dolly_live_take.hpp"

#include <cmath>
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

    // 4. parse_target_pid coverage for live_take start/stop payloads.
    {
        check(parse_target_pid("") == 0u, "live_take empty target_pid is 0");
        check(parse_target_pid("id=10\ncancel=0\n") == 0u, "live_take absent target_pid is 0");
        check(parse_target_pid("id=10\ntarget_pid=54321\n") == 54321u,
              "live_take parses target_pid");
        check(parse_target_pid("  Target_Pid = 9001 \r\n") == 9001u,
              "live_take case-insensitive CRLF target_pid");
        check(parse_target_pid("# target_pid=777\nid=10\n") == 0u,
              "live_take ignores commented target_pid");
        check(parse_target_pid("target_pid=99999999999\n") == 0u,
              "live_take rejects uint32 overflow target_pid");
        check(parse_target_pid("target_pid=abc\n") == 0u,
              "live_take rejects non-numeric target_pid");
    }

    // 5. parse_max_duration_s defaults, clamping, and invalid inputs.
    {
        check(std::fabs(parse_max_duration_s("") - kDefaultMaxDurationSeconds) < 1e-6,
              "empty payload uses default max_duration_s");
        check(std::fabs(parse_max_duration_s("id=1\n") - kDefaultMaxDurationSeconds) < 1e-6,
              "absent max_duration_s uses default");
        check(std::fabs(parse_max_duration_s("max_duration_s=120.5\n") - 120.5) < 1e-6,
              "valid max_duration_s parsed");
        check(std::fabs(parse_max_duration_s("  MAX_DURATION_S = 45 \r\n") - 45.0) < 1e-6,
              "case-insensitive CRLF max_duration_s parsed");
        check(std::fabs(parse_max_duration_s("max_duration_s=1.0\n") - kMinMaxDurationSeconds) <
                  1e-6,
              "low max_duration_s clamped to kMinMaxDurationSeconds");
        check(std::fabs(parse_max_duration_s("max_duration_s=99999\n") -
                        kMaxMaxDurationSeconds) < 1e-6,
              "high max_duration_s clamped to kMaxMaxDurationSeconds");
        check(std::fabs(parse_max_duration_s("max_duration_s=0\n") - kDefaultMaxDurationSeconds) <
                  1e-6,
              "zero max_duration_s falls back to default");
        check(std::fabs(parse_max_duration_s("max_duration_s=-10\n") -
                        kDefaultMaxDurationSeconds) < 1e-6,
              "negative max_duration_s falls back to default");
        check(std::fabs(parse_max_duration_s("max_duration_s=nan\n") -
                        kDefaultMaxDurationSeconds) < 1e-6,
              "nan max_duration_s falls back to default");
        check(std::fabs(parse_max_duration_s("max_duration_s=abc\n") -
                        kDefaultMaxDurationSeconds) < 1e-6,
              "garbage max_duration_s falls back to default");
        check(std::fabs(parse_max_duration_s("max_duration_s=\n") - kDefaultMaxDurationSeconds) <
                  1e-6,
              "empty max_duration_s falls back to default");
        check(std::fabs(parse_max_duration_s("# max_duration_s=15\n") -
                        kDefaultMaxDurationSeconds) < 1e-6,
              "commented max_duration_s ignored");
        const std::string overlong = "max_duration_s=" + std::string(80, '9') + "\n";
        check(std::fabs(parse_max_duration_s(overlong) - kDefaultMaxDurationSeconds) < 1e-6,
              "overlong max_duration_s falls back to default");
    }

    // 6. inject_truncated_by_limit_json injection, idempotence, and malformed fallback.
    {
        const std::string inj_true = inject_truncated_by_limit_json("{\"version\":1}", true);
        check(inj_true == "{\"version\":1,\"truncated_by_limit\":true}",
              "inject_truncated_by_limit_json inserts true before closing brace");

        const std::string inj_false = inject_truncated_by_limit_json("{\"version\":1}", false);
        check(inj_false == "{\"version\":1,\"truncated_by_limit\":false}",
              "inject_truncated_by_limit_json inserts false before closing brace");

        check(inject_truncated_by_limit_json(inj_true, false) == inj_true,
              "inject_truncated_by_limit_json is idempotent when field already exists");

        check(inject_truncated_by_limit_json("not-json", true) == "not-json",
              "inject_truncated_by_limit_json leaves string without closing brace unchanged");

        LiveTakeCapture cap{};
        cap.request.id = 101;
        const std::string full =
            inject_truncated_by_limit_json(serialize_capture_json(cap), true);
        const std::string suffix = ",\"truncated_by_limit\":true}";
        check(full.size() >= suffix.size() &&
                  full.compare(full.size() - suffix.size(), suffix.size(), suffix) == 0,
              "inject_truncated_by_limit_json appends cleanly onto serialize_capture_json");
    }

    if (g_failures) {
        std::fprintf(stderr, "live_take_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("live_take_tests: OK\n");
    return 0;
}
