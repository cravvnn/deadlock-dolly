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
    // Strip trailing zeros after decimal point for compact JSON.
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

}  // namespace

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

    // Map lowercase bone name -> bind skeleton index.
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
        // Skip root bones (parent < 0) so PlacedObject.angles owns world yaw.
        if (bind_skeleton.parents[bind_idx] >= 0)
            skip[bind_idx] = 0;
    }

    std::vector<rig::Quat> target_local;
    rig::local_rotations(bind_skeleton.parents, target_model, target_local);
    return rig::freeze_overrides(bind_skeleton, classes, target_local, skip, cap, min_deg);
}

void solve_track_poses(const rig::Skeleton& bind_skeleton, HeroTrack& track,
                       std::size_t cap, float min_deg) {
    if (!rig::valid_skeleton(bind_skeleton))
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
    out += "]}\n";
    return out;
}

}  // namespace dolly::replay_lift
