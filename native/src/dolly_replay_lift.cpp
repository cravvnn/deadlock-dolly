#include "dolly_replay_lift.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <unordered_map>

namespace dolly::replay_lift {
namespace {

std::string trim_copy(std::string_view text) {
    std::size_t start = 0;
    while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start])))
        ++start;
    std::size_t end = text.size();
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1])))
        --end;
    return std::string(text.substr(start, end - start));
}

std::string lower_copy(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool finite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) &&
           std::fabs(v[0]) < 1e7f && std::fabs(v[1]) < 1e7f && std::fabs(v[2]) < 1e7f;
}

bool finite4(const float v[4]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) &&
           std::isfinite(v[3]);
}

bool unit_quat4(const float q[4], float tolerance = 0.05f) noexcept {
    if (!finite4(q))
        return false;
    const float norm = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    return std::isfinite(norm) && std::fabs(norm - 1.0f) <= tolerance;
}

void append_json_string(std::string& out, std::string_view text) {
    out.push_back('"');
    for (unsigned char c : text) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", unsigned(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void append_json_double(std::string& out, double value, int precision = 4) {
    if (!std::isfinite(value))
        value = 0.0;
    if (std::fabs(value) < 1e-6)
        value = 0.0;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", precision, value);
    char* dot = std::strchr(buf, '.');
    if (dot) {
        char* end = buf + std::strlen(buf) - 1;
        while (end > dot && *end == '0')
            *end-- = '\0';
        if (end == dot)
            *end = '\0';
    }
    if (std::strcmp(buf, "-0") == 0)
        out += "0";
    else
        out += buf;
}

void append_json_vec3(std::string& out, const float v[3], int precision = 3) {
    out.push_back('[');
    append_json_double(out, v[0], precision);
    out.push_back(',');
    append_json_double(out, v[1], precision);
    out.push_back(',');
    append_json_double(out, v[2], precision);
    out.push_back(']');
}

void append_json_vec3d(std::string& out, const double v[3], int precision = 4) {
    out.push_back('[');
    append_json_double(out, v[0], precision);
    out.push_back(',');
    append_json_double(out, v[1], precision);
    out.push_back(',');
    append_json_double(out, v[2], precision);
    out.push_back(']');
}

}

bool classify_scene_entity(std::string_view designer_name, std::string_view model_path,
                           std::string& out_kind, int& out_priority) noexcept {
    try {
        out_kind.clear();
        out_priority = 3;
        const std::string dn = lower_copy(designer_name);
        std::string mp = lower_copy(model_path);
        std::replace(mp.begin(), mp.end(), '\\', '/');

        if (mp.size() < 12 || mp.rfind("models/", 0) != 0)
            return false;
        const bool is_vmdl = (mp.size() >= 5 && mp.compare(mp.size() - 5, 5, ".vmdl") == 0) ||
                             (mp.size() >= 7 && mp.compare(mp.size() - 7, 7, ".vmdl_c") == 0);
        if (!is_vmdl)
            return false;
        auto has = [](const std::string& s, const char* needle) {
            return s.find(needle) != std::string::npos;
        };
        if (has(mp, "viewmodel") || has(mp, "/skybox") || has(mp, "sky_") || has(mp, "trigger") ||
            has(mp, "dev/") || has(mp, "error.vmdl") || has(mp, "editor/") ||
            has(mp, "_gib") || has(mp, "/piece_") || has(mp, "/debris")) {
            return false;
        }
        if (dn == "player" || dn == "citadel_player_pawn" || dn == "worldent" ||
            dn == "worldspawn" || has(dn, "viewmodel") || has(dn, "trigger_") ||
            has(dn, "env_") || has(dn, "info_") || has(dn, "light_") || has(dn, "func_brush") ||
            has(dn, "point_")) {
            return false;
        }
        if (has(dn, "ragdoll") && !has(dn, "manager")) {
            out_kind = "ragdoll";
            out_priority = 1;
            return true;
        }
        if (has(mp, "models/heroes_staging/") || has(mp, "models/heroes_wip/") ||
            has(mp, "models/heroes/")) {
            if (!has(mp, "turret") && !has(mp, "zombietrooper") && !has(mp, "wall") &&
                !has(mp, "statue") && !has(mp, "portal") && !has(mp, "door") &&
                !has(mp, "bomb") && !has(mp, "trolley") && !has(dn, "turret") &&
                !has(dn, "deployable")) {
                return false;
            }
        }

        if (has(dn, "boss_tier1") || has(dn, "boss_tier_1") || has(dn, "barrack_boss") ||
            has(mp, "boss_tier_01") || has(mp, "brazier_guardian") || has(mp, "boss_defense")) {
            out_kind = "guardian";
            out_priority = 1;
            return true;
        }
        if (has(dn, "boss_tier2") || has(dn, "boss_tier_2") || has(mp, "boss_tier_02") ||
            has(mp, "boss_tier2") || has(mp, "sun_walker")) {
            out_kind = "walker";
            out_priority = 1;
            return true;
        }
        if (has(dn, "boss_tier3") || has(dn, "boss_tier_3") || has(dn, "patron") ||
            has(mp, "patron_amber") || has(mp, "patron_sapphire") || has(mp, "core_amber") ||
            has(mp, "core_sapphire") || has(mp, "end_core")) {
            out_kind = "patron";
            out_priority = 1;
            return true;
        }
        if (has(dn, "destroyable_building") || has(dn, "shrine") || has(mp, "core_shrine") ||
            has(mp, "effigy_")) {
            out_kind = "shrine";
            out_priority = 1;
            return true;
        }
        if (has(dn, "boss_mid") || has(dn, "midboss") || has(mp, "midboss") ||
            has(mp, "boss_temple")) {
            out_kind = "mid_boss";
            out_priority = 1;
            return true;
        }

        if (has(dn, "trooper_neutral") || has(dn, "super_neutral") || has(dn, "neutral") ||
            has(mp, "neutral_") || has(mp, "gargoyle") || has(mp, "slot_machine") ||
            has(mp, "sinner")) {
            out_kind = "neutral";
            out_priority = 2;
            return true;
        }
        if (has(dn, "trooper") || has(mp, "models/npc_units/troopers/") ||
            has(mp, "zombietrooper") || has(mp, "medic_model")) {
            out_kind = "trooper";
            out_priority = 2;
            return true;
        }
        if (has(dn, "turret") || has(dn, "deployable") || has(mp, "turret")) {
            out_kind = "turret";
            out_priority = 2;
            return true;
        }
        if (has(mp, "models/npc/") || has(mp, "models/npc_units/")) {
            out_kind = "npc";
            out_priority = 2;
            return true;
        }

        if (has(dn, "breakable") || has(dn, "crate") || has(dn, "pickup") || has(dn, "urn") ||
            has(dn, "idol") || has(dn, "powerup") || has(mp, "props_gameplay/") ||
            has(mp, "gold_crate") || has(mp, "crystal_crate") || has(mp, "models/items/")) {
            out_kind = "breakable";
            out_priority = 3;
            return true;
        }
        if (has(dn, "prop_dynamic") || has(dn, "prop_physics") || has(dn, "citadel_") ||
            has(mp, "models/props_") || has(mp, "models/clutter/") ||
            has(mp, "models/furniture/") || has(mp, "models/vehicles/")) {
            out_kind = "prop";
            out_priority = 3;
            return true;
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool parse_request_text(std::string_view text, ReplayLiftRequest& out) noexcept {
    try {
        ReplayLiftRequest parsed;
        std::size_t pos = 0;
        while (pos < text.size()) {
            std::size_t nl = text.find('\n', pos);
            if (nl == std::string_view::npos)
                nl = text.size();
            const std::string line = trim_copy(text.substr(pos, nl - pos));
            pos = nl + 1;
            if (line.empty() || line[0] == '#')
                continue;
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = lower_copy(trim_copy(std::string_view(line).substr(0, eq)));
            const std::string val = trim_copy(std::string_view(line).substr(eq + 1));
            if (key == "id") {
                parsed.id = std::strtoull(val.c_str(), nullptr, 10);
            } else if (key == "start_tick") {
                parsed.start_tick = std::max(0, std::atoi(val.c_str()));
            } else if (key == "end_tick") {
                parsed.end_tick = std::max(0, std::atoi(val.c_str()));
            } else if (key == "sample_hz") {
                parsed.sample_hz =
                    std::clamp(std::atoi(val.c_str()), kMinSampleHz, kMaxSampleHz);
            } else if (key == "max_heroes") {
                parsed.max_heroes = std::clamp(std::atoi(val.c_str()), 1, kMaxHeroes);
            } else if (key == "max_samples") {
                parsed.max_samples = std::clamp(std::atoi(val.c_str()), 1, kMaxSamples);
            } else if (key == "filter_mode") {
                const int mode = std::clamp(std::atoi(val.c_str()), 0, 2);
                parsed.filter = static_cast<HeroFilter>(mode);
            } else if (key == "selected_handle") {
                parsed.selected_handle =
                    static_cast<std::uint32_t>(std::strtoul(val.c_str(), nullptr, 10));
            } else if (key == "include_scene_entities") {
                parsed.include_scene_entities = (val != "0" && lower_copy(val) != "false");
            } else if (key == "include_ragdolls") {
                parsed.include_ragdolls = (val != "0" && lower_copy(val) != "false");
            } else if (key == "max_scene_entities") {
                parsed.max_scene_entities =
                    std::clamp(std::atoi(val.c_str()), 0, kMaxSceneEntities);
            } else if (key == "scene_radius") {
                const float r = std::strtof(val.c_str(), nullptr);
                if (std::isfinite(r) && r > 0.0f)
                    parsed.scene_radius = std::clamp(r, 256.0f, kMaxSceneRadius);
            } else if (key == "output_path") {
                parsed.output_path = val;
            } else if (key == "offsets") {
                std::array<std::uint32_t, 8> vals{};
                int idx = 0;
                std::size_t start = 0;
                bool ok_all = true;
                while (idx < 8 && start < val.size()) {
                    std::size_t comma = val.find(',', start);
                    if (comma == std::string::npos)
                        comma = val.size();
                    const std::string tok = trim_copy(std::string_view(val).substr(start, comma - start));
                    const unsigned long v = std::strtoul(tok.c_str(), nullptr, 10);
                    if (v < 8 || v > 0x8000) {
                        ok_all = false;
                        break;
                    }
                    vals[idx++] = static_cast<std::uint32_t>(v);
                    start = comma + 1;
                }
                if (ok_all && idx == 8) {
                    parsed.offsets = vals;
                    parsed.has_offsets = true;
                }
            }
        }
        if (parsed.id == 0 || parsed.output_path.empty())
            return false;
        if (parsed.end_tick > 0 && parsed.end_tick < parsed.start_tick)
            std::swap(parsed.start_tick, parsed.end_tick);
        out = std::move(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

RawValidationStats validate_hero_raw_bones(const HeroTrack& track) noexcept {
    RawValidationStats stats;
    const std::size_t n = std::min(track.frame_count, track.frames.size());
    stats.total_samples = n;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& frame = track.frames[i];
        const std::size_t count = std::min<std::size_t>(frame.bone_count, frame.transforms.size());
        bool all_finite = finite3(frame.origin) && finite3(frame.angles) && count > 0;
        bool all_unit = count > 0;
        for (std::size_t b = 0; b < count; ++b) {
            const auto& xf = frame.transforms[b];
            if (!finite3(xf.pos) || !std::isfinite(xf.scale) || !finite4(xf.quat))
                all_finite = false;
            if (!unit_quat4(xf.quat))
                all_unit = false;
        }
        if (all_finite)
            ++stats.finite_samples;
        if (all_unit)
            ++stats.unit_quat_samples;
        if (i > 0) {
            const auto& prev = track.frames[i - 1];
            const double dx = double(frame.origin[0]) - prev.origin[0];
            const double dy = double(frame.origin[1]) - prev.origin[1];
            const double dz = double(frame.origin[2]) - prev.origin[2];
            const double root_dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (std::isfinite(root_dist) && root_dist > stats.max_root_motion_u)
                stats.max_root_motion_u = root_dist;

            const std::size_t common =
                std::min<std::size_t>(count, std::min<std::size_t>(prev.bone_count, prev.transforms.size()));
            double frame_max_bone = 0.0;
            for (std::size_t b = 0; b < common; ++b) {
                const auto& a = prev.transforms[b];
                const auto& c = frame.transforms[b];
                const double bx = double(c.pos[0]) - a.pos[0];
                const double by = double(c.pos[1]) - a.pos[1];
                const double bz = double(c.pos[2]) - a.pos[2];
                const double dist = std::sqrt(bx * bx + by * by + bz * bz);
                if (std::isfinite(dist) && dist > frame_max_bone)
                    frame_max_bone = dist;
            }
            if (frame_max_bone > stats.max_bone_motion_u)
                stats.max_bone_motion_u = frame_max_bone;
            if (frame_max_bone > 1e-3 || root_dist > 1e-3)
                ++stats.non_zero_motion_samples;
        }
    }
    return stats;
}

std::vector<rig::BoneOverride> solve_frame_pose_overrides(
    const rig::Skeleton& bind_skeleton,
    const std::vector<rig::BoneClass>& classes,
    const std::vector<std::string>& live_bone_names,
    const std::vector<std::uint32_t>& live_source_indices,
    const HeroBoneFrame& frame,
    std::size_t cap,
    float min_deg) {
    if (!rig::valid_skeleton(bind_skeleton) || classes.size() != bind_skeleton.size())
        return {};
    std::vector<rig::BoneTransform> bind_model;
    if (!rig::solve_model(bind_skeleton, {}, bind_model) ||
        bind_model.size() != bind_skeleton.size())
        return {};

    std::unordered_map<std::string, std::size_t> name_to_bind;
    name_to_bind.reserve(bind_skeleton.size());
    for (std::size_t i = 0; i < bind_skeleton.size(); ++i)
        name_to_bind.emplace(lower_copy(bind_skeleton.names[i]), i);

    std::vector<rig::BoneTransform> target_model = bind_model;
    std::vector<char> skip(bind_skeleton.size(), 1);
    const std::size_t live_n = std::min(live_bone_names.size(), live_source_indices.size());
    const std::size_t xf_n = std::min<std::size_t>(frame.bone_count, frame.transforms.size());
    for (std::size_t i = 0; i < live_n; ++i) {
        const std::uint32_t src = live_source_indices[i];
        if (src >= xf_n)
            continue;
        const auto it = name_to_bind.find(lower_copy(live_bone_names[i]));
        if (it == name_to_bind.end())
            continue;
        const std::size_t bind_idx = it->second;
        const auto& raw = frame.transforms[src];
        if (!unit_quat4(raw.quat, 0.25f))
            continue;
        target_model[bind_idx].rotation =
            rig::quat_normalize({raw.quat[0], raw.quat[1], raw.quat[2], raw.quat[3]});
        if (finite3(raw.pos)) {
            target_model[bind_idx].position[0] = raw.pos[0];
            target_model[bind_idx].position[1] = raw.pos[1];
            target_model[bind_idx].position[2] = raw.pos[2];
        }
        skip[bind_idx] = 0;
    }

    std::vector<rig::Quat> target_local;
    rig::local_rotations(bind_skeleton.parents, target_model, target_local);
    return rig::freeze_overrides(bind_skeleton, classes, target_local, skip, cap, min_deg);
}

static void solve_frame_root_offset(const rig::Skeleton& bind_skeleton,
                                    const std::vector<rig::BoneTransform>& bind_model,
                                    const std::unordered_map<std::string, std::size_t>& name_to_bind,
                                    const std::vector<rig::BoneClass>& classes,
                                    const std::vector<std::string>& live_bone_names,
                                    const std::vector<std::uint32_t>& live_source_indices,
                                    HeroBoneFrame& frame) noexcept {
    frame.has_root = false;
    frame.root_pos[0] = frame.root_pos[1] = frame.root_pos[2] = 0.0f;
    frame.root_rot[0] = frame.root_rot[1] = frame.root_rot[2] = 0.0f;
    if (bind_model.size() != bind_skeleton.size() || classes.size() != bind_skeleton.size())
        return;

    std::size_t pelvis_bind = bind_skeleton.size();
    std::size_t pelvis_src = ~std::size_t(0);
    std::size_t root_bind = bind_skeleton.size();
    std::size_t root_src = ~std::size_t(0);
    const std::size_t live_n = std::min(live_bone_names.size(), live_source_indices.size());
    const std::size_t xf_n = std::min<std::size_t>(frame.bone_count, frame.transforms.size());
    for (std::size_t i = 0; i < live_n; ++i) {
        const std::uint32_t src = live_source_indices[i];
        if (src >= xf_n)
            continue;
        const auto it = name_to_bind.find(lower_copy(live_bone_names[i]));
        if (it == name_to_bind.end())
            continue;
        const std::size_t bi = it->second;
        if (classes[bi].role == rig::Role::Pelvis && pelvis_bind == bind_skeleton.size()) {
            pelvis_bind = bi;
            pelvis_src = src;
        }
        if (bind_skeleton.parents[bi] < 0 && root_bind == bind_skeleton.size()) {
            root_bind = bi;
            root_src = src;
        }
    }
    const std::size_t chosen_bind = (pelvis_bind < bind_skeleton.size()) ? pelvis_bind : root_bind;
    const std::size_t chosen_src = (pelvis_bind < bind_skeleton.size()) ? pelvis_src : root_src;
    if (chosen_bind >= bind_skeleton.size() || chosen_src >= xf_n)
        return;
    const auto& live_xf = frame.transforms[chosen_src];
    if (!finite3(live_xf.pos))
        return;

    // Account for any root bone rotation applied to bind_model[chosen_bind].position.
    float ref_pos[3]{bind_model[chosen_bind].position[0], bind_model[chosen_bind].position[1],
                     bind_model[chosen_bind].position[2]};
    if (root_bind < bind_skeleton.size() && root_src < xf_n && root_bind != chosen_bind &&
        unit_quat4(frame.transforms[root_src].quat, 0.25f)) {
        const rig::Quat q_live = rig::quat_normalize({frame.transforms[root_src].quat[0],
                                                      frame.transforms[root_src].quat[1],
                                                      frame.transforms[root_src].quat[2],
                                                      frame.transforms[root_src].quat[3]});
        const rig::Quat q_bind = rig::quat_normalize(bind_model[root_bind].rotation);
        const rig::Quat q_delta = rig::quat_normalize(rig::quat_multiply(q_live, rig::quat_conjugate(q_bind)));
        const float rel[3]{ref_pos[0] - bind_model[root_bind].position[0],
                           ref_pos[1] - bind_model[root_bind].position[1],
                           ref_pos[2] - bind_model[root_bind].position[2]};
        const float tx = 2.0f * (q_delta.y * rel[2] - q_delta.z * rel[1]);
        const float ty = 2.0f * (q_delta.z * rel[0] - q_delta.x * rel[2]);
        const float tz = 2.0f * (q_delta.x * rel[1] - q_delta.y * rel[0]);
        ref_pos[0] = bind_model[root_bind].position[0] + rel[0] + q_delta.w * tx +
                     (q_delta.y * tz - q_delta.z * ty);
        ref_pos[1] = bind_model[root_bind].position[1] + rel[1] + q_delta.w * ty +
                     (q_delta.z * tx - q_delta.x * tz);
        ref_pos[2] = bind_model[root_bind].position[2] + rel[2] + q_delta.w * tz +
                     (q_delta.x * ty - q_delta.y * tx);
    }

    float max_d = 0.0f;
    for (int a = 0; a < 3; ++a) {
        const float d = std::clamp(live_xf.pos[a] - ref_pos[a], -rig::kRootPositionLimit,
                                   rig::kRootPositionLimit);
        frame.root_pos[a] = std::isfinite(d) ? d : 0.0f;
        max_d = std::max(max_d, std::abs(frame.root_pos[a]));
    }
    frame.has_root = max_d > 0.05f;
}

void solve_track_poses(const rig::Skeleton& bind_skeleton, HeroTrack& track,
                       std::size_t cap, float min_deg) {
    if (!rig::valid_skeleton(bind_skeleton))
        return;
    const auto classes = rig::classify(bind_skeleton);
    std::vector<rig::BoneTransform> bind_model;
    const bool have_bind = rig::solve_model(bind_skeleton, {}, bind_model) &&
                           bind_model.size() == bind_skeleton.size();
    std::unordered_map<std::string, std::size_t> name_to_bind;
    name_to_bind.reserve(bind_skeleton.size());
    for (std::size_t i = 0; i < bind_skeleton.size(); ++i)
        name_to_bind.emplace(lower_copy(bind_skeleton.names[i]), i);
    const std::size_t n = std::min(track.frame_count, track.frames.size());
    for (std::size_t i = 0; i < n; ++i) {
        track.frames[i].pose_bones = solve_frame_pose_overrides(
            bind_skeleton, classes, track.bone_names, track.bone_source_indices,
            track.frames[i], cap, min_deg);
        if (have_bind) {
            solve_frame_root_offset(bind_skeleton, bind_model, name_to_bind, classes,
                                    track.bone_names, track.bone_source_indices, track.frames[i]);
        }
    }
}

void solve_scene_entity_poses(const rig::Skeleton& bind_skeleton, SceneEntityTrack& track,
                              std::size_t cap, float min_deg) {
    if (!track.has_skeleton || !rig::valid_skeleton(bind_skeleton))
        return;
    const auto classes = rig::classify(bind_skeleton);
    const std::size_t n = std::min(track.frame_count, track.frames.size());
    for (std::size_t i = 0; i < n; ++i) {
        track.frames[i].pose_bones = solve_frame_pose_overrides(
            bind_skeleton, classes, track.bone_names, track.bone_source_indices,
            track.frames[i], cap, min_deg);
    }
}

std::string serialize_lift_json(const ReplayLiftCapture& capture) {
    std::string out;
    out.reserve(65536);
    out += "{\"version\":";
    out += std::to_string(kFormatVersion);
    out += ",\"request_id\":";
    out += std::to_string(capture.request.id);
    out += ",\"demo_name\":";
    append_json_string(out, capture.demo_name);
    out += ",\"start_tick\":";
    out += std::to_string(capture.request.start_tick);
    out += ",\"end_tick\":";
    out += std::to_string(capture.request.end_tick);
    out += ",\"sample_hz\":";
    out += std::to_string(capture.request.sample_hz);
    out += ",\"tick_rate\":";
    append_json_double(out, capture.tick_rate, 3);
    out += ",\"filter_mode\":";
    out += std::to_string(static_cast<int>(capture.request.filter));
    if (!capture.error.empty()) {
        out += ",\"error\":";
        append_json_string(out, capture.error);
    }
    out += ",\"camera\":{\"valid\":";
    out += capture.camera.valid ? "true" : "false";
    out += ",\"position\":";
    append_json_vec3d(out, capture.camera.position, 3);
    out += ",\"angles\":";
    append_json_vec3d(out, capture.camera.angles, 3);
    out += ",\"fov\":";
    append_json_double(out, capture.camera.fov, 3);
    out += "},\"camera_samples\":[";
    for (std::size_t ci = 0; ci < capture.camera_samples.size(); ++ci) {
        if (ci > 0)
            out.push_back(',');
        const auto& cs = capture.camera_samples[ci];
        out += "{\"tick\":";
        out += std::to_string(cs.tick);
        out += ",\"time_s\":";
        append_json_double(out, cs.time_s, 4);
        out += ",\"position\":";
        append_json_vec3d(out, cs.position, 3);
        out += ",\"angles\":";
        append_json_vec3d(out, cs.angles, 3);
        out += ",\"fov\":";
        append_json_double(out, cs.fov, 3);
        out.push_back('}');
    }
    out += "],\"heroes\":[";

    for (std::size_t hi = 0; hi < capture.heroes.size(); ++hi) {
        if (hi > 0)
            out.push_back(',');
        const auto& hero = capture.heroes[hi];
        const auto stats = validate_hero_raw_bones(hero);
        const std::size_t n = std::min(hero.frame_count, hero.frames.size());
        out += "{\"handle\":";
        out += std::to_string(hero.handle);
        out += ",\"entity_index\":";
        out += std::to_string(hero.entity_index);
        out += ",\"model_path\":";
        append_json_string(out, hero.model_path);
        out += ",\"bone_count\":";
        out += std::to_string(hero.bone_names.size());
        out += ",\"sample_count\":";
        out += std::to_string(n);
        out += ",\"raw_validation\":{\"total_samples\":";
        out += std::to_string(stats.total_samples);
        out += ",\"finite_samples\":";
        out += std::to_string(stats.finite_samples);
        out += ",\"unit_quat_samples\":";
        out += std::to_string(stats.unit_quat_samples);
        out += ",\"non_zero_motion_samples\":";
        out += std::to_string(stats.non_zero_motion_samples);
        out += ",\"max_bone_motion_u\":";
        append_json_double(out, stats.max_bone_motion_u, 4);
        out += ",\"max_root_motion_u\":";
        append_json_double(out, stats.max_root_motion_u, 4);
        out += "},\"samples\":[";

        for (std::size_t si = 0; si < n; ++si) {
            if (si > 0)
                out.push_back(',');
            const auto& f = hero.frames[si];
            out += "{\"tick\":";
            out += std::to_string(f.tick);
            out += ",\"time_s\":";
            append_json_double(out, f.time_s, 4);
            out += ",\"origin\":";
            append_json_vec3(out, f.origin, 3);
            out += ",\"angles\":";
            append_json_vec3(out, f.angles, 3);
            if (f.is_ragdoll) {
                out += ",\"is_ragdoll\":true";
            }
            out += ",\"pose_bones\":{";
            for (std::size_t bi = 0; bi < f.pose_bones.size(); ++bi) {
                if (bi > 0)
                    out.push_back(',');
                char key_buf[16];
                std::snprintf(key_buf, sizeof(key_buf), "%08x", f.pose_bones[bi].key);
                append_json_string(out, key_buf);
                out.push_back(':');
                const float ang[3] = {f.pose_bones[bi].angles.pitch,
                                      f.pose_bones[bi].angles.yaw,
                                      f.pose_bones[bi].angles.roll};
                append_json_vec3(out, ang, 2);
            }
            out += "}}";
        }
        out += "]}";
    }
    out += "],\"scene_entities\":[";
    for (std::size_t si = 0; si < capture.scene_entities.size(); ++si) {
        if (si > 0)
            out.push_back(',');
        const auto& ent = capture.scene_entities[si];
        const std::size_t n = std::min(ent.frame_count, ent.frames.size());
        out += "{\"handle\":";
        out += std::to_string(ent.handle);
        out += ",\"entity_index\":";
        out += std::to_string(ent.entity_index);
        out += ",\"kind\":";
        append_json_string(out, ent.kind);
        out += ",\"designer_name\":";
        append_json_string(out, ent.designer_name);
        out += ",\"model_path\":";
        append_json_string(out, ent.model_path);
        out += ",\"priority\":";
        out += std::to_string(ent.priority);
        out += ",\"has_skeleton\":";
        out += ent.has_skeleton ? "true" : "false";
        out += ",\"bone_count\":";
        out += std::to_string(ent.bone_names.size());
        out += ",\"sample_count\":";
        out += std::to_string(n);
        const double spawn_t = (ent.spawn_time_s >= 0.0)
                                   ? ent.spawn_time_s
                                   : (n > 0 ? ent.frames[0].time_s : -1.0);
        const double despawn_t = (ent.despawn_time_s >= 0.0)
                                     ? ent.despawn_time_s
                                     : (n > 0 ? ent.frames[n - 1].time_s : -1.0);
        out += ",\"spawn_time_s\":";
        append_json_double(out, spawn_t, 4);
        out += ",\"despawn_time_s\":";
        append_json_double(out, despawn_t, 4);
        out += ",\"samples\":[";
        for (std::size_t fi = 0; fi < n; ++fi) {
            if (fi > 0)
                out.push_back(',');
            const auto& f = ent.frames[fi];
            out += "{\"tick\":";
            out += std::to_string(f.tick);
            out += ",\"time_s\":";
            append_json_double(out, f.time_s, 4);
            out += ",\"origin\":";
            append_json_vec3(out, f.origin, 3);
            out += ",\"angles\":";
            append_json_vec3(out, f.angles, 3);
            if (!f.pose_bones.empty()) {
                out += ",\"pose_bones\":{";
                for (std::size_t bi = 0; bi < f.pose_bones.size(); ++bi) {
                    if (bi > 0)
                        out.push_back(',');
                    char key_buf[16];
                    std::snprintf(key_buf, sizeof(key_buf), "%08x", f.pose_bones[bi].key);
                    append_json_string(out, key_buf);
                    out.push_back(':');
                    const float ang[3] = {f.pose_bones[bi].angles.pitch,
                                          f.pose_bones[bi].angles.yaw,
                                          f.pose_bones[bi].angles.roll};
                    append_json_vec3(out, ang, 2);
                }
                out += "}";
            }
            out.push_back('}');
        }
        out += "]}";
    }
    out += "]}\n";
    return out;
}

}
