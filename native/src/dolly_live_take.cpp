#include "dolly_live_take.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dolly::live_take {
namespace {

std::string trim_copy(std::string_view s) {
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return std::string(s.substr(a, b - a));
}

std::string lower_copy(std::string_view s) {
    std::string out(s.size(), '\0');
    for (std::size_t i = 0; i < s.size(); ++i)
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    return out;
}

void append_json_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20 || c >= 0x7f) {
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

void append_json_double(std::string& out, double v, int precision = 4) {
    if (!std::isfinite(v))
        v = 0.0;
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.*f", precision, v);
    out += buf;
}

void append_json_vec3f(std::string& out, const float v[3], int precision = 3) {
    out.push_back('[');
    append_json_double(out, v[0], precision);
    out.push_back(',');
    append_json_double(out, v[1], precision);
    out.push_back(',');
    append_json_double(out, v[2], precision);
    out.push_back(']');
}

} // namespace

bool parse_start_request(std::string_view text, LiveTakeStartRequest& out) noexcept {
    try {
        LiveTakeStartRequest parsed;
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
            } else if (key == "sample_hz") {
                parsed.sample_hz = std::clamp(std::atoi(val.c_str()), kMinSampleHz, kMaxSampleHz);
            } else if (key == "max_samples") {
                parsed.max_samples = std::clamp(std::atoi(val.c_str()), 1, kMaxSamples);
            } else if (key == "capture_vfx") {
                parsed.capture_vfx = (val != "0" && lower_copy(val) != "false");
            } else if (key == "bake_mode") {
                parsed.solve_against_idle = (lower_copy(val) == "pose_keys");
            } else if (key == "target_model") {
                parsed.target_model = val;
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
                    const std::string tok =
                        trim_copy(std::string_view(val).substr(start, comma - start));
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
        out = std::move(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

bool parse_stop_request(std::string_view text, LiveTakeStopRequest& out) noexcept {
    try {
        LiveTakeStopRequest parsed;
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
            } else if (key == "cancel") {
                parsed.cancel = (val != "0" && lower_copy(val) != "false");
            }
        }
        if (parsed.id == 0)
            return false;
        out = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

bool is_ignored_vpcf_path(std::string_view normalized) noexcept {
    auto has = [&](std::string_view needle) noexcept {
        return normalized.find(needle) != std::string_view::npos;
    };
    return has("particles/error/") || has("particles/dev/") ||
           has("particles/deadlock_cine/") || has("particles/ui/") ||
           has("particles/hud/") || has("particles/environment/") ||
           has("particles/ambient/") || has("particles/hideout/") ||
           has("particles/skybox/") || has("particles/rain") ||
           has("particles/snow") || has("particles/fog") ||
           has("_hud_") || has("_ui_") || has("minimap") || has("crosshair") ||
           has("outline") || has("selection_ring") || has("ping_");
}

bool normalize_vpcf_path(std::string_view raw, char* out, std::size_t out_cap) noexcept {
    if (!out || out_cap < 24 || raw.empty())
        return false;
    std::size_t len = 0;
    for (unsigned char c : raw) {
        if (c == '\0')
            break;
        if (c == '\\')
            c = '/';
        if (c >= 'A' && c <= 'Z')
            c = static_cast<unsigned char>(c - 'A' + 'a');
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '.' || c == '/' || c == '-';
        if (!ok)
            return false;
        if (len + 1 >= out_cap)
            return false;
        out[len++] = static_cast<char>(c);
    }
    out[len] = '\0';
    std::string_view sv(out, len);
    // Strip leading slashes if any.
    while (!sv.empty() && sv.front() == '/') {
        sv.remove_prefix(1);
    }
    if (sv.size() != len) {
        std::memmove(out, sv.data(), sv.size());
        len = sv.size();
        out[len] = '\0';
        sv = std::string_view(out, len);
    }
    // Strip compiled `_c` suffix so Stage FX receives canonical `particles/.../*.vpcf`.
    if (len > 7 && sv.substr(len - 7) == ".vpcf_c") {
        len -= 2;
        out[len] = '\0';
        sv = std::string_view(out, len);
    }
    if (len < 16 || sv.substr(0, 10) != "particles/" || sv.substr(len - 5) != ".vpcf")
        return false;
    if (sv.find("..") != std::string_view::npos)
        return false;
    if (is_ignored_vpcf_path(sv))
        return false;
    return true;
}

std::string serialize_capture_json(const LiveTakeCapture& capture) {
    std::string out;
    out.reserve(65536);
    out += "{\"version\":";
    out += std::to_string(kFormatVersion);
    out += ",\"request_id\":";
    out += std::to_string(capture.request.id);
    out += ",\"cancelled\":";
    out += capture.cancelled ? "true" : "false";
    out += ",\"sample_hz\":";
    out += std::to_string(capture.request.sample_hz);
    out += ",\"pawn_model_path\":";
    append_json_string(out, capture.pawn_model_path);
    out += ",\"solved_skeleton_path\":";
    append_json_string(out, capture.solved_skeleton_path);
    if (!capture.error.empty()) {
        out += ",\"error\":";
        append_json_string(out, capture.error);
    }
    out += ",\"frames\":[";
    const std::size_t n = std::min(capture.hero.frame_count, capture.hero.frames.size());
    for (std::size_t fi = 0; fi < n; ++fi) {
        if (fi > 0)
            out.push_back(',');
        const auto& f = capture.hero.frames[fi];
        out += "{\"t\":";
        append_json_double(out, f.time_s, 4);
        out += ",\"origin\":";
        append_json_vec3f(out, f.origin, 3);
        out += ",\"angles\":";
        append_json_vec3f(out, f.angles, 3);
        out += ",\"eye_angles\":";
        append_json_vec3f(out, f.eye_angles, 3);
        const float ez = (fi < capture.eye_z.size()) ? capture.eye_z[fi] : 0.0f;
        out += ",\"eye_z\":";
        append_json_double(out, ez, 2);
        if (f.has_root) {
            out += ",\"root_pos\":";
            append_json_vec3f(out, f.root_pos, 3);
        }
        out += ",\"bones\":[";
        for (std::size_t bi = 0; bi < f.pose_bones.size(); ++bi) {
            if (bi > 0)
                out.push_back(',');
            const auto& ov = f.pose_bones[bi];
            char hex_key[12];
            std::snprintf(hex_key, sizeof(hex_key), "%08x", ov.key);
            out += "[\"";
            out += hex_key;
            out += "\",";
            append_json_double(out, ov.angles.pitch, 2);
            out.push_back(',');
            append_json_double(out, ov.angles.yaw, 2);
            out.push_back(',');
            append_json_double(out, ov.angles.roll, 2);
            out.push_back(']');
        }
        out += "]}";
    }
    out += "],\"vfx\":[";
    const std::size_t vn = std::min(capture.vfx_count, capture.vfx_events.size());
    for (std::size_t vi = 0; vi < vn; ++vi) {
        if (vi > 0)
            out.push_back(',');
        const auto& ev = capture.vfx_events[vi];
        out += "{\"path\":";
        append_json_string(out, ev.path);
        out += ",\"start_s\":";
        append_json_double(out, ev.start_s, 4);
        out += ",\"end_s\":";
        append_json_double(out, ev.end_s, 4);
        out += ",\"attached\":";
        out += ev.attached_to_hero ? "true" : "false";
        out += ",\"hero_origin\":";
        append_json_vec3f(out, ev.hero_origin, 3);
        out += ",\"hero_yaw\":";
        append_json_double(out, ev.hero_yaw, 2);
        out += ",\"cp0\":";
        append_json_vec3f(out, ev.cp0, 3);
        if (ev.has_cp1) {
            out += ",\"cp1\":";
            append_json_vec3f(out, ev.cp1, 3);
        }
        out += ",\"keys\":[";
        const std::size_t kn = std::min(ev.key_count, kMaxVfxKeys);
        for (std::size_t ki = 0; ki < kn; ++ki) {
            if (ki > 0)
                out.push_back(',');
            const auto& k = ev.keys[ki];
            out += "{\"t\":";
            append_json_double(out, k.time_s, 4);
            out += ",\"cp0\":";
            append_json_vec3f(out, k.cp0, 3);
            if (k.has_cp1) {
                out += ",\"cp1\":";
                append_json_vec3f(out, k.cp1, 3);
            }
            out.push_back('}');
        }
        out += "]}";
    }
    out += "],\"vfx_diag\":{\"max_active_seen\":";
    out += std::to_string(capture.vfx_diag.max_active_seen);
    out += ",\"baseline_count\":";
    out += std::to_string(capture.vfx_diag.baseline_count);
    out += ",\"new_effects_seen\":";
    out += std::to_string(capture.vfx_diag.new_effects_seen);
    out += ",\"passed_offsets\":";
    out += std::to_string(capture.vfx_diag.passed_offsets);
    out += ",\"passed_cp0\":";
    out += std::to_string(capture.vfx_diag.passed_cp0);
    out += ",\"passed_owner\":";
    out += std::to_string(capture.vfx_diag.passed_owner);
    out += ",\"passed_path\":";
    out += std::to_string(capture.vfx_diag.passed_path);
    if (capture.vfx_diag.sample_raw_path[0]) {
        out += ",\"sample_raw_path\":";
        append_json_string(out, capture.vfx_diag.sample_raw_path);
    }
    out += "}}";
    return out;
}

} // namespace dolly::live_take
